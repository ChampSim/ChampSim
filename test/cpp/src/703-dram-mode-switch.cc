#include <algorithm>
#include <catch.hpp>

#include "defaults.hpp"
#include "dram_controller.h"

// A switch between reads and writes drops the requests that are scheduled but not yet on the data bus. The rows they opened stay open, and a row that is
// still being activated opens when it would have.
namespace
{
struct mode_switch_bench {
  static constexpr std::size_t bank = 3;
  static constexpr std::size_t n_cas = 36;

  MEMORY_CONTROLLER uut{champsim::modules::ModuleBuilder{"t703_uut", "DRAM", champsim::defaults::default_memory_controller()}
                            .add_parameter("channels", std::size_t{1})
                            .add_parameter("n_rp", std::size_t{36})
                            .add_parameter("n_rcd", std::size_t{36})
                            .add_parameter("n_cas", n_cas)};
  DRAM_CHANNEL& chan = uut.channels[0];

  mode_switch_bench()
  {
    uut.warmup = false;
    chan.warmup = false;
    chan._operate();
  }

  // The n-th block in this row of the bank
  champsim::address block(std::size_t op_bank, std::size_t row, std::size_t n) const
  {
    for (uint64_t addr = 0;; addr += BLOCK_SIZE) {
      champsim::address candidate{addr};
      if (chan.bank_request_index(candidate) == op_bank && chan.address_mapping.get_row(candidate) == row && n-- == 0) {
        return candidate;
      }
    }
  }

  void add(DRAM_CHANNEL::queue_type& queue, champsim::address addr) const
  {
    champsim::request req;
    req.address = addr;
    auto slot = std::find_if(std::begin(queue), std::end(queue), [](const auto& entry) { return !entry.has_value(); });
    REQUIRE(slot != std::end(queue));
    *slot = DRAM_CHANNEL::request_type{req};
    slot->value().forward_checked = false;
    slot->value().ready_time = chan.current_time;
  }

  void read_and_finish(champsim::address addr)
  {
    add(chan.RQ, addr);
    while (std::any_of(std::begin(chan.RQ), std::end(chan.RQ), [](const auto& entry) { return entry.has_value(); })) {
      chan._operate();
    }
  }

  // Schedule a read, let it run for some cycles, then fill the write queue to force the switch. Returns when the first write, to `write_row` of the same
  // bank, will have its data, counted from when that write is scheduled.
  champsim::chrono::clock::duration write_latency_after_switch(std::size_t read_row, long cycles, std::size_t write_row)
  {
    add(chan.RQ, block(bank, read_row, 1));
    for (long i = 0; i < cycles; ++i) {
      chan._operate();
    }
    REQUIRE(chan.bank_request[bank].valid);

    const auto write = block(bank, write_row, 2);
    add(chan.WQ, write);
    for (std::size_t i = 1; i < std::size(chan.WQ) * 7 / 8; ++i) {
      add(chan.WQ, block(bank + 1, i, 0));
    }

    while (!chan.write_mode || !chan.bank_request[bank].valid) {
      chan._operate();
    }
    REQUIRE(chan.bank_request[bank].pkt->value().address == write);
    return chan.bank_request[bank].ready_time - chan.current_time;
  }
};
} // namespace

SCENARIO("A row that is open when the DRAM changes mode stays open")
{
  GIVEN("A bank with an open row and a scheduled read to it")
  {
    mode_switch_bench b;
    b.read_and_finish(b.block(b.bank, 5, 0));

    WHEN("The channel switches to writes and the first write is to the same row")
    {
      const auto latency = b.write_latency_after_switch(5, 4, 5);
      THEN("The write is a row buffer hit") { REQUIRE(latency == b.chan.tCAS); }
    }

    WHEN("The channel switches to writes and the first write is to another row")
    {
      const auto latency = b.write_latency_after_switch(5, 4, 6);
      THEN("The write has to close the open row first") { REQUIRE(latency == b.chan.tRP + b.chan.tRCD + b.chan.tCAS); }
    }
  }
}

SCENARIO("A row that is being activated when the DRAM changes mode opens on time")
{
  GIVEN("A closed bank with a read that has started to activate its row")
  {
    mode_switch_bench b;
    const long elapsed = GENERATE(4, 20);

    WHEN("The channel switches to writes and the first write is to the same row")
    {
      const auto latency = b.write_latency_after_switch(5, elapsed, 5);
      THEN("The write waits for the rest of the activation, but does not activate the row again")
      {
        REQUIRE(latency > b.chan.tCAS);
        REQUIRE(latency < b.chan.tRCD + b.chan.tCAS);
      }
    }

    WHEN("The channel switches to writes and the first write is to another row")
    {
      const auto latency = b.write_latency_after_switch(5, elapsed, 6);
      THEN("The write waits for the rest of the activation, then closes the row") { REQUIRE(latency > b.chan.tRP + b.chan.tRCD + b.chan.tCAS); }
    }
  }
}
