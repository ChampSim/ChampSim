#include "dram_bench.hpp"

namespace
{
constexpr std::size_t bank = 3;
constexpr std::size_t other_bank = 4;
} // namespace

SCENARIO("The DRAM changes to writes when the write queue is 7/8 full")
{
  GIVEN("A read, and one write less than that")
  {
    dram_bench b;
    b.read(b.block(bank, 5, 0));
    for (std::size_t i = 1; i < std::size(b.chan.WQ) * 7 / 8; ++i) {
      b.add(b.chan.WQ, b.block(other_bank, i, 0));
    }
    b.operate();
    REQUIRE_FALSE(b.chan.write_mode);

    WHEN("One more write arrives")
    {
      b.add(b.chan.WQ, b.block(other_bank, 100, 0));
      b.operate();
      THEN("The mode changes") { REQUIRE(b.chan.write_mode); }
    }
  }
}

SCENARIO("A row that is open when the DRAM changes mode stays open")
{
  GIVEN("A bank with an open row and an issued read to it")
  {
    dram_bench b;
    b.read_and_finish(b.block(bank, 5, 0));
    b.wait_for_column(b.read(b.block(bank, 5, 1)));
    const auto read_done = b.chan.data_transfers.back().ready_time;

    WHEN("The channel changes to writes and the first write is to the same row")
    {
      const auto column = b.wait_for_column(b.fill_write_queue(other_bank, b.block(bank, 5, 2)));
      THEN("The write is a row buffer hit, and its data follow the read a turn-around later")
      {
        REQUIRE(b.chan.sim_stats.WQ_ROW_BUFFER_HIT == 1);
        REQUIRE(column + b.cycles(36) == read_done + b.cycles(80));
      }
    }

    WHEN("The channel changes to writes and the first write is to another row")
    {
      const auto column = b.wait_for_column(b.fill_write_queue(other_bank, b.block(bank, 6, 0)));
      THEN("The write closes the open row after the read has finished")
      {
        REQUIRE(b.chan.sim_stats.WQ_ROW_BUFFER_HIT == 0);
        REQUIRE(column >= read_done + b.cycles(36 + 36));
      }
    }
  }
}

SCENARIO("A row that is being activated when the DRAM changes mode opens on time")
{
  GIVEN("A closed bank with a read that has started to activate its row")
  {
    dram_bench b;
    b.read(b.block(bank, 5, 0));
    b.operate();
    const auto activated = b.chan.current_time;
    const int elapsed = GENERATE(1, 10, 30);
    for (int i = 0; i < elapsed; ++i) {
      b.operate();
    }
    REQUIRE(std::size(b.chan.column_requests) == 1);

    WHEN("The channel changes to writes and the first write is to the same row")
    {
      const auto column = b.wait_for_column(b.fill_write_queue(other_bank, b.block(bank, 5, 1)));
      THEN("The write uses the activation that the read has started")
      {
        REQUIRE(b.chan.sim_stats.WQ_ROW_BUFFER_HIT == 1);
        REQUIRE(column >= activated + b.cycles(36));
      }
    }

    WHEN("The channel changes to writes and the first write is to another row")
    {
      const auto column = b.wait_for_column(b.fill_write_queue(other_bank, b.block(bank, 6, 0)));
      THEN("The write closes the row, which has to be open for tRAS first")
      {
        REQUIRE(b.chan.sim_stats.WQ_ROW_BUFFER_HIT == 0);
        REQUIRE(column == activated + b.cycles(80 + 36 + 36));
      }
    }
  }
}

SCENARIO("The DRAM finishes the reads that it has issued when it changes mode")
{
  GIVEN("Several issued reads to the open row of a bank, and one read to another row that has to wait for them")
  {
    const std::size_t num_issued = 4;
    dram_bench b;
    b.read_and_finish(b.block(bank, 5, 0));
    for (std::size_t i = 1; i <= num_issued; ++i) {
      b.read(b.block(bank, 5, i));
    }
    b.operate_until([&] { return std::size(b.chan.data_transfers) == num_issued; });
    const auto waiting = b.read(b.block(bank, 6, 0));

    WHEN("The write queue fills")
    {
      const auto last_read_done = b.chan.data_transfers.back().ready_time;
      const auto write = b.fill_write_queue(other_bank, b.block(bank, 5, num_issued + 1));
      b.operate();
      REQUIRE(b.chan.write_mode);

      THEN("The issued reads return on time, and the other read waits for the writes")
      {
        const auto times = b.wait_for(num_issued);
        REQUIRE(times.back() == last_read_done);
        REQUIRE(waiting->has_value());
        REQUIRE_FALSE(waiting->value().scheduled);
      }

      THEN("The first write uses the data bus a turn-around after the last issued read")
      {
        const auto column = b.wait_for_column(write);
        REQUIRE(column + b.cycles(36) == last_read_done + b.cycles(80));
      }
    }
  }
}

SCENARIO("The DRAM puts off the reads that it has not issued when it changes mode")
{
  GIVEN("A closed bank with a read that has started to activate its row, and a younger read to another row")
  {
    dram_bench b;
    const auto read = b.read(b.block(bank, 5, 0));
    b.operate();
    REQUIRE(read->value().scheduled);
    b.read(b.block(bank, 6, 0));

    WHEN("The write queue fills")
    {
      b.fill_write_queue(other_bank, b.block(other_bank, 100, 0));
      b.operate();
      REQUIRE(b.chan.write_mode);
      REQUIRE_FALSE(read->value().scheduled);

      THEN("The reads are served after the writes, still in order, and neither is a row buffer hit")
      {
        b.operate_until([&] { return !b.chan.write_mode; });
        REQUIRE(read->has_value());
        b.wait_for(2);
        REQUIRE(b.returned.front().address == b.block(bank, 5, 0));
        REQUIRE(b.chan.sim_stats.RQ_ROW_BUFFER_HIT == 0);
        REQUIRE(b.chan.sim_stats.RQ_ROW_BUFFER_MISS == 2);
      }
    }
  }
}

SCENARIO("A read after a write waits for the write data")
{
  GIVEN("A channel that is serving writes, and a read to a row that is open")
  {
    dram_bench b;
    b.read_and_finish(b.block(bank, 5, 0));
    b.fill_write_queue(other_bank, b.block(other_bank, 100, 0));
    b.operate();
    REQUIRE(b.chan.write_mode);
    const auto read = b.read(b.block(bank, 5, 1));

    WHEN("The channel changes back to reads")
    {
      b.operate_until([&] { return !b.chan.write_mode; });
      // The last write has just finished: they all go to one bank, so there is only one at a time
      const auto last_write_done = b.chan.current_time;

      THEN("Less than three quarters of the write queue are left") { REQUIRE(b.count_writes() == static_cast<long>(std::size(b.chan.WQ)) * 3 / 4 - 1); }

      THEN("The data of the read follow a turn-around later") { REQUIRE(b.wait_for_column(read) + b.cycles(36) == last_write_done + b.cycles(80)); }
    }
  }
}
