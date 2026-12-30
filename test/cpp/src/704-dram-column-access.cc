#include "dram_bench.hpp"

// Requests to the open row of a bank overlap: the next column command follows as soon as the data bus will be free for its data.
SCENARIO("Reads to the open row of a bank overlap")
{
  GIVEN("A bank with an open row")
  {
    dram_bench b;
    b.read_and_finish(b.block(3, 5, 0));
    const auto start = b.chan.current_time;

    WHEN("A single read to that row arrives")
    {
      b.read(b.block(3, 5, 1));
      const auto times = b.wait_for(1);

      THEN("It takes one cycle to schedule, the column latency, and one burst") { REQUIRE(times.at(0) == start + b.cycles(1 + 36 + 4)); }
    }

    WHEN("Several reads to that row arrive")
    {
      for (std::size_t i = 1; i <= 6; ++i) {
        b.read(b.block(3, 5, i));
      }
      const auto times = b.wait_for(6);

      THEN("Their data follow each other, one burst and the bank group delay apart")
      {
        for (long i = 0; i < 6; ++i) {
          REQUIRE(times.at(static_cast<std::size_t>(i)) == start + b.cycles(41 + 5 * i));
        }
      }
    }
  }

  GIVEN("Two banks of different bank groups with open rows")
  {
    dram_bench b;
    const std::size_t other_group = 3 + b.chan.address_mapping.banks();
    b.read_and_finish(b.block(3, 5, 0));
    b.read_and_finish(b.block(other_group, 5, 0));
    const auto start = b.chan.current_time;

    WHEN("Reads to both arrive in turns")
    {
      for (std::size_t i = 0; i < 6; ++i) {
        b.read(b.block(i % 2 == 0 ? 3 : other_group, 5, 1 + i / 2));
      }
      const auto times = b.wait_for(6);

      THEN("Their data fill the data bus")
      {
        for (long i = 0; i < 6; ++i) {
          REQUIRE(times.at(static_cast<std::size_t>(i)) == start + b.cycles(41 + 4 * i));
        }
      }
    }
  }

  GIVEN("A 32-bit channel and two banks of different bank groups with open rows")
  {
    dram_bench b{1, 4};
    const std::size_t other_group = 3 + b.chan.address_mapping.banks();
    b.read_and_finish(b.block(3, 5, 0));
    b.read_and_finish(b.block(other_group, 5, 0));
    const auto start = b.chan.current_time;

    WHEN("A read to each arrives")
    {
      b.read(b.block(3, 5, 1));
      b.read(b.block(other_group, 5, 1));
      const auto times = b.wait_for(2);

      THEN("A burst takes twice as long")
      {
        REQUIRE(times.at(0) == start + b.cycles(1 + 36 + 8));
        REQUIRE(times.at(1) == start + b.cycles(1 + 36 + 8 + 8));
      }
    }
  }
}

SCENARIO("A read to another row waits for the data of the open row")
{
  GIVEN("A bank with an open row and two reads to it")
  {
    dram_bench b;
    b.read_and_finish(b.block(3, 5, 0));
    b.read(b.block(3, 5, 1));
    b.operate();
    b.read(b.block(3, 5, 2));
    b.operate();

    WHEN("A read to another row arrives, and then one more to the open row")
    {
      b.read(b.block(3, 6, 0));
      b.operate();
      b.read(b.block(3, 5, 3));
      const auto times = b.wait_for(4);

      THEN("The bank serves them in order")
      {
        const std::vector<champsim::address> expected{b.block(3, 5, 1), b.block(3, 5, 2), b.block(3, 6, 0), b.block(3, 5, 3)};
        REQUIRE(std::equal(std::begin(expected), std::end(expected), std::begin(b.returned), std::end(b.returned),
                           [](const auto& addr, const auto& response) { return addr == response.address; }));
        REQUIRE(times.at(2) == times.at(1) + b.cycles(36 + 36 + 36 + 4));
        // The second row was opened 76 cycles ago, and has to stay open for 80
        REQUIRE(times.at(3) == times.at(2) + b.cycles(4 + 36 + 36 + 36 + 4));
      }
    }
  }
}

SCENARIO("Every channel of a memory controller returns its reads")
{
  GIVEN("A memory controller with several channels")
  {
    const std::size_t num_channels = GENERATE(as<std::size_t>{}, 1, 2, 4);
    dram_bench b{num_channels};

    WHEN("Reads to one row arrive at each channel")
    {
      for (std::size_t channel = 0; channel < num_channels; ++channel) {
        for (std::size_t i = 0; i < 4; ++i) {
          b.read(b.block(3, 5, i, channel), channel);
        }
      }
      b.wait_for(4 * num_channels);

      THEN("All of them return, and nothing is left")
      {
        REQUIRE(std::all_of(std::begin(b.uut.channels), std::end(b.uut.channels), [](const auto& chan) {
          return std::empty(chan.column_requests) && std::empty(chan.data_transfers)
                 && std::none_of(std::begin(chan.RQ), std::end(chan.RQ), [](const auto& entry) { return entry.has_value(); });
        }));
      }
    }
  }
}
