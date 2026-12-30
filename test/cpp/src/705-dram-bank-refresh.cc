#include "dram_bench.hpp"

SCENARIO("A bank that is refreshing does not hold up the other banks")
{
  GIVEN("A bank that starts its refresh later than the others, because it is busy with a read when the refresh is due")
  {
    dram_bench b;
    b.operate_until([&] { return b.chan.current_time.time_since_epoch() >= b.chan.tREF - b.cycles(20); });
    b.read(b.block(3, 5, 0));
    const auto read_done = b.wait_for(1).at(0);
    b.returned.clear();

    WHEN("A read to this bank arrives, and then one to another bank")
    {
      b.read(b.block(3, 5, 1));
      b.operate();
      b.read(b.block(4, 5, 0));
      const auto times = b.wait_for(2);

      THEN("The other bank returns its read first, since its refresh is done first") { REQUIRE(b.returned.front().address == b.block(4, 5, 0)); }

      THEN("The first bank activates its row again when its refresh is done")
      {
        // The row was opened 76 cycles before the read was done, and has to stay open for 80. The refresh of an 8 Gbit chip takes sqrt(8) x 80 = 226.3 cycles.
        // Then the read opens its row and takes 36 + 36 + 4 cycles.
        REQUIRE(times.at(1) == read_done + b.cycles(4 + 227 + 76));
      }
    }
  }
}

SCENARIO("A refresh waits for the data of the bank")
{
  GIVEN("A bank whose row has been open for long, and an issued read to it when the refresh is due")
  {
    dram_bench b;
    b.read_and_finish(b.block(3, 5, 0));
    b.operate_until([&] { return b.chan.current_time.time_since_epoch() >= b.chan.tREF - b.cycles(20); });
    b.read(b.block(3, 5, 1));
    const auto read_done = b.wait_for(1).at(0);
    b.returned.clear();

    WHEN("Another read to this bank arrives")
    {
      b.read(b.block(3, 5, 2));
      const auto times = b.wait_for(1);
      THEN("The refresh has started after the data, and has closed the row") { REQUIRE(times.at(0) == read_done + b.cycles(227 + 76)); }
    }
  }
}
