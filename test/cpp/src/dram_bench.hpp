#ifndef TEST_DRAM_BENCH_HPP
#define TEST_DRAM_BENCH_HPP

#include <algorithm>
#include <catch.hpp>
#include <deque>
#include <vector>

#include "defaults.hpp"
#include "dram_controller.h"

// A memory controller with the timing of DDR5-4800, whose queues are filled by hand
struct dram_bench {
  using time_point = champsim::chrono::clock::time_point;

  MEMORY_CONTROLLER uut;
  DRAM_CHANNEL& chan = uut.channels.front();
  std::deque<champsim::response> returned{};

  explicit dram_bench(std::size_t num_channels = 1, long channel_width = 8)
      : uut(champsim::modules::ModuleBuilder{"dram_bench_uut", "DRAM", champsim::defaults::default_memory_controller()}
                .add_parameter("channels", num_channels)
                .add_parameter("channel_width", champsim::data::bytes{channel_width})
                .add_parameter("dbus_period", champsim::chrono::picoseconds{208})
                .add_parameter("mc_period", champsim::chrono::picoseconds{416})
                .add_parameter("rows", std::size_t{65536})
                .add_parameter("n_rp", std::size_t{36})
                .add_parameter("n_rcd", std::size_t{36})
                .add_parameter("n_cas", std::size_t{36})
                .add_parameter("n_ras", std::size_t{80}))
  {
    uut.warmup = false;
    for (auto& channel : uut.channels) {
      channel.warmup = false;
    }
    operate();
  }

  // The timings are 36-36-36-80 cycles. A burst of a 64-bit channel takes 4 cycles, and one more within a bank group.
  champsim::chrono::clock::duration cycles(long count) const { return count * chan.clock_period; }

  void operate()
  {
    for (auto& channel : uut.channels) {
      channel._operate();
    }
  }

  // Operate until this is true, and give the time
  template <typename F>
  time_point operate_until(F&& done)
  {
    for (long cycles = 0; !done(); ++cycles) {
      REQUIRE(cycles < 100000);
      operate();
    }
    return chan.current_time;
  }

  // The n-th block in this row of the bank
  champsim::address block(std::size_t bank, std::size_t row, std::size_t n, std::size_t channel = 0) const
  {
    const auto& map = chan.address_mapping;
    const uint64_t row_size = map.columns() * map.banks() * map.bankgroups() * map.ranks() * map.channels() * static_cast<uint64_t>(chan.channel_width.count());
    for (uint64_t addr = row * row_size;; addr += BLOCK_SIZE) {
      champsim::address candidate{addr};
      if (map.get_channel(candidate) == channel && chan.bank_request_index(candidate) == bank && map.get_row(candidate) == row && n-- == 0) {
        return candidate;
      }
    }
  }

  DRAM_CHANNEL::queue_type::iterator add(DRAM_CHANNEL::queue_type& queue, champsim::address addr) const
  {
    champsim::request req;
    req.address = addr;
    auto slot = std::find_if(std::begin(queue), std::end(queue), [](const auto& entry) { return !entry.has_value(); });
    REQUIRE(slot != std::end(queue));
    *slot = DRAM_CHANNEL::request_type{req};
    slot->value().forward_checked = false;
    slot->value().ready_time = chan.current_time;
    return slot;
  }

  DRAM_CHANNEL::queue_type::iterator read(champsim::address addr, std::size_t channel = 0)
  {
    auto slot = add(uut.channels.at(channel).RQ, addr);
    slot->value().to_return = {&returned};
    return slot;
  }

  // Fill the write queue up to the point where the channel changes to writes. The first write is to this address, and each of the others is to another row of
  // another bank.
  DRAM_CHANNEL::queue_type::iterator fill_write_queue(std::size_t other_bank, champsim::address first)
  {
    auto slot = add(chan.WQ, first);
    for (std::size_t i = 1; i < std::size(chan.WQ) * 7 / 8; ++i) {
      add(chan.WQ, block(other_bank, i, 0));
    }
    return slot;
  }

  long count_writes() const
  {
    return std::count_if(std::begin(chan.WQ), std::end(chan.WQ), [](const auto& entry) { return entry.has_value(); });
  }

  void read_and_finish(champsim::address addr)
  {
    auto slot = read(addr);
    operate_until([slot] { return !slot->has_value(); });
    returned.clear();
  }

  // Operate until this many reads have returned, and give the times at which they did
  std::vector<time_point> wait_for(std::size_t count)
  {
    std::vector<time_point> times;
    operate_until([&] {
      times.resize(std::size(returned), chan.current_time);
      return std::size(times) >= count;
    });
    return times;
  }

  // Operate until this request has its column command, and give the time of the command
  time_point wait_for_column(DRAM_CHANNEL::queue_type::iterator pkt)
  {
    auto find = [&] {
      return std::find_if(std::begin(chan.data_transfers), std::end(chan.data_transfers), [pkt](const auto& x) { return x.pkt == pkt; });
    };
    operate_until([&] { return find() != std::end(chan.data_transfers); });
    return find()->ready_time - chan.DRAM_DBUS_RETURN_TIME - chan.tCAS;
  }
};

#endif
