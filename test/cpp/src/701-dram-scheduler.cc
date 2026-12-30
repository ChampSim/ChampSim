#include <algorithm>
#include <catch.hpp>
#include <cfenv>
#include <cmath>

#include "defaults.hpp"
#include "dram_controller.h"
#include "mocks.hpp"

std::vector<uint64_t> dram_test(MEMORY_CONTROLLER* uut, std::vector<champsim::channel::request_type>* packet_stream, std::vector<uint64_t>* arriv_time)
{
  auto start_time = uut->current_time;

  auto ins_begin = std::begin(uut->channels[0].RQ);
  // load requests into controller
  std::transform(std::cbegin(*packet_stream), std::cend(*packet_stream), std::cbegin(*arriv_time), ins_begin,
                 [period = uut->clock_period, start_time](auto pkt, uint64_t cycle) {
                   auto r_pkt = DRAM_CHANNEL::request_type{pkt};
                   r_pkt.forward_checked = false;
                   r_pkt.scheduled = false;
                   r_pkt.ready_time = start_time + cycle * period;
                   return r_pkt;
                 });

  // carry out operates, record request scheduling order
  std::vector<bool> last_scheduled(packet_stream->size(), false);
  std::vector<uint64_t> scheduled_order(std::size(*arriv_time), 0);

  while (std::any_of(std::begin(scheduled_order), std::end(scheduled_order), [](auto x) { return x == 0; })) {
    // operate mem controller
    uut->_operate();
    // get scheduled requests
    std::vector<bool> next_scheduled{};
    std::transform(std::begin(uut->channels[0].RQ), std::end(uut->channels[0].RQ), std::back_inserter(next_scheduled),
                   [](const auto& entry) { return ((entry.has_value() && entry.value().scheduled) || !entry.has_value()); });

    // search for newly scheduled requests
    auto chunk_begin = std::begin(next_scheduled);
    auto chunk_end = std::end(next_scheduled);
    while (chunk_begin != chunk_end) {
      std::tie(chunk_begin, std::ignore) = std::mismatch(chunk_begin, chunk_end, std::cbegin(last_scheduled));
      // found newly scheduled request
      if (chunk_begin != chunk_end) {
        scheduled_order[static_cast<uint64_t>(std::distance(std::begin(next_scheduled), chunk_begin))] =
            static_cast<uint64_t>(uut->current_time.time_since_epoch() / (uut->clock_period));
        break;
      }
    }
    // update vector of scheduled requests
    last_scheduled = next_scheduled;
  }
  return (scheduled_order);
}

SCENARIO("A series of reads arrive at the memory controller and are reordered")
{
  GIVEN("A request stream to the memory controller")
  {
    const auto clock_period = champsim::chrono::picoseconds{3200};
    const std::size_t trp_cycles = 2;
    const std::size_t trcd_cycles = 2;
    const std::size_t tcas_cycles = 38;
    const std::size_t tras_cycles = 4;
    const std::size_t DRAM_CHANNELS = 1;
    const std::size_t DRAM_BANKS = 8;
    const std::size_t DRAM_RANKS = 8;
    const std::size_t DRAM_BANKGROUPS = 2;
    const std::size_t DRAM_COLUMNS = 128;
    const std::size_t DRAM_ROWS = 65536;
    const std::size_t PREFETCH_SIZE = 8;
    const std::size_t REFRESHES_PER_PERIOD = 8192;

    // is actually either 1, 2, or 3 since timing of 33% greater doesn't work out well
    const std::size_t bankgroup_reaccess_delay_l = 1;

    MEMORY_CONTROLLER uut{champsim::modules::ModuleBuilder{"t701_uut", "DRAM", champsim::defaults::default_memory_controller()}
                              .add_parameter("dbus_period", clock_period)
                              .add_parameter("mc_period", champsim::chrono::picoseconds{clock_period * 2})
                              .add_parameter("n_rp", trp_cycles)
                              .add_parameter("n_rcd", trcd_cycles)
                              .add_parameter("n_cas", tcas_cycles)
                              .add_parameter("n_ras", tras_cycles)
                              .add_parameter("channels", DRAM_CHANNELS)
                              .add_parameter("banks", DRAM_BANKS)
                              .add_parameter("ranks", DRAM_RANKS)
                              .add_parameter("bankgroups", DRAM_BANKGROUPS)
                              .add_parameter("columns", DRAM_COLUMNS)
                              .add_parameter("rows", DRAM_ROWS)
                              .add_parameter("refreshes_per_period", REFRESHES_PER_PERIOD)
                              .add_parameter("channel_width", champsim::data::bytes{PREFETCH_SIZE})};
    // test
    uut.warmup = false;
    uut.channels[0].warmup = false;
    // packets need address
    /*
     * | row address | rank index | column address | bank index | channel | block offset |
     */
    std::vector<uint64_t> row_access = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0};
    std::vector<uint64_t> col_access = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21};
    std::vector<uint64_t> bak_access = {0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 6};
    std::vector<uint64_t> bakg_access = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0};
    std::vector<uint64_t> arriv_time = {3, 4, 2, 0, 1, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 20, 18, 19};
    // we can expect the previous listed accesses to be reordered as such, as long as bank accesses are sufficiently lengthy
    // such that we can allocate requests to 6 additional banks before the first bank is done. The timing for the memory controller
    // is set within this test, so we can always expect this to be the case.

    // The first access of each bank is taken when it arrives. All accesses that follow each other go to the same bank group, so their column commands are one
    // burst and the bank group delay apart. A bank takes an access to another row once the data of the last one has been transferred.
    const std::size_t burst_cycles = PREFETCH_SIZE / 2;
    const auto column_command = [&](std::size_t n) { // of the n-th bank to be served
      return arriv_time[3] + 1 + trcd_cycles + n * (burst_cycles + bankgroup_reaccess_delay_l);
    };
    const auto second_access = [&](std::size_t n) {
      return column_command(n) + tcas_cycles + burst_cycles;
    };
    const auto third_access = [&](std::size_t n) {
      return second_access(n) + trp_cycles + trcd_cycles + tcas_cycles + burst_cycles;
    };

    // In banks 0 and 6, an access follows one to the same row. The bank takes it in the cycle after the column command of the first.
    std::vector<uint64_t> expected_cycles = {column_command(1) + 1, second_access(3), arriv_time[2],
                                             arriv_time[3] + 1,     second_access(0), third_access(0),
                                             arriv_time[6],         second_access(2), third_access(2),
                                             arriv_time[9] + 1, // the channel takes the second access of bank 0 in the cycle before
                                             second_access(4),      third_access(4),  arriv_time[12],
                                             second_access(5),      third_access(5),  arriv_time[15],
                                             second_access(6),      third_access(6),  second_access(7) + trp_cycles + trcd_cycles + 1,
                                             arriv_time[19],        second_access(7)};

    std::vector<champsim::channel::request_type> packet_stream;
    for (uint64_t i = 0; i < row_access.size(); i++) {
      auto pkt_type = access_type::LOAD;
      champsim::channel::request_type r;
      r.type = pkt_type;
      uint64_t chan_size = 8;
      uint64_t pref_size = 8;
      uint64_t offset = 0;
      champsim::address_slice block_slice{champsim::dynamic_extent{champsim::data::bits{champsim::lg2(chan_size * pref_size)}, champsim::data::bits{offset}},
                                          0};
      offset += champsim::lg2(chan_size * pref_size);
      champsim::address_slice channel_slice{champsim::dynamic_extent{champsim::data::bits{champsim::lg2(DRAM_CHANNELS) + offset}, champsim::data::bits{offset}},
                                            0};
      offset += champsim::lg2(DRAM_CHANNELS);
      champsim::address_slice bankgroup_slice{
          champsim::dynamic_extent{champsim::data::bits{champsim::lg2(DRAM_BANKGROUPS) + offset}, champsim::data::bits{offset}}, bakg_access[i]};
      offset += champsim::lg2(DRAM_BANKGROUPS);
      champsim::address_slice bank_slice{champsim::dynamic_extent{champsim::data::bits{champsim::lg2(DRAM_BANKS) + offset}, champsim::data::bits{offset}},
                                         bak_access[i]};
      offset += champsim::lg2(DRAM_BANKS);
      champsim::address_slice column_slice{
          champsim::dynamic_extent{champsim::data::bits{champsim::lg2(DRAM_COLUMNS / PREFETCH_SIZE) + offset}, champsim::data::bits{offset}}, col_access[i]};
      offset += champsim::lg2(DRAM_COLUMNS / PREFETCH_SIZE);
      champsim::address_slice rank_slice{champsim::dynamic_extent{champsim::data::bits{champsim::lg2(DRAM_RANKS) + offset}, champsim::data::bits{offset}}, 0};
      offset += champsim::lg2(DRAM_RANKS);
      champsim::address_slice row_slice{champsim::dynamic_extent{champsim::data::bits{64}, champsim::data::bits{offset}}, row_access[i]};
      r.address = champsim::address{champsim::splice(row_slice, rank_slice, column_slice, bank_slice, bankgroup_slice, channel_slice, block_slice)};
      r.v_address = champsim::address{};
      r.instr_id = i;
      r.response_requested = false;
      packet_stream.push_back(r);
    }
    WHEN("The memory controller is operated")
    {
      std::vector<uint64_t> observed_cycles = dram_test(&uut, &packet_stream, &arriv_time);
      THEN("The memory controller scheduled packets according to the FR-FCFS scheme")
      {
        REQUIRE_THAT(observed_cycles, Catch::Matchers::RangeEquals(expected_cycles));
      }
    }
  }
}
