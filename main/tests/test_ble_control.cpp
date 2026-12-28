// Host tests for the BLE control service's mailbox and gate
// (crosspad-platform-idf BleControlMailbox.hpp, BleControlGate.hpp).
#include <catch2/catch_test_macros.hpp>

#include "BleControlGate.hpp"
#include "BleControlMailbox.hpp"

using crosspad::BleControlGate;
using crosspad::BleControlMailbox;
using State = BleControlGate::State;
using Answer = BleControlGate::Answer;

TEST_CASE("a connection is asked about once and waits for the answer")
{
    BleControlGate gate;
    CHECK(gate.request(1, 0) == State::Ask);
    CHECK(gate.request(1, 10) == State::Waiting);
    gate.answer(1, Answer::Allow, 20);
    CHECK(gate.request(1, 30) == State::Allowed);
}

TEST_CASE("the first connection, number 0, is asked about too")
{
    BleControlGate gate;
    CHECK(gate.request(0, 0) == State::Ask);
}

TEST_CASE("an Allow ends with its connection")
{
    BleControlGate gate;
    gate.request(1, 0);
    gate.answer(1, Answer::Allow, 10);
    CHECK(gate.request(2, 20) == State::Ask);
    CHECK(gate.request(2, 30) == State::Waiting);
}

TEST_CASE("a late Allow for a gone connection does not reach the next one")
{
    BleControlGate gate;
    gate.request(1, 0);
    gate.request(2, 10);
    gate.answer(1, Answer::Allow, 20);
    CHECK(gate.request(2, 30) == State::Waiting);
}

TEST_CASE("an answer counts once")
{
    BleControlGate gate;
    gate.request(1, 0);
    gate.answer(1, Answer::None, 10);
    gate.answer(1, Answer::Allow, 20);
    CHECK(gate.request(1, 30) == State::Denied);
}

TEST_CASE("after a Deny new connections are refused quietly for a while")
{
    BleControlGate gate;
    gate.request(1, 0);
    gate.answer(1, Answer::Deny, 1000);
    CHECK(gate.request(1, 1001) == State::Denied);
    CHECK(gate.request(2, 1000 + BleControlGate::kQuietAfterDenyMs - 1) == State::Denied);
    CHECK(gate.request(3, 1000 + BleControlGate::kQuietAfterDenyMs) == State::Ask);
}

TEST_CASE("an unanswered question may be asked again by the next connection")
{
    BleControlGate gate;
    gate.request(1, 0);
    gate.answer(1, Answer::None, 13000);
    CHECK(gate.request(1, 13001) == State::Denied);
    CHECK(gate.request(2, 13002) == State::Ask);
}

TEST_CASE("the mailbox names each connection by its generation")
{
    BleControlMailbox box;
    char command[192];
    uint32_t generation = 0;
    const uint8_t line[] = {'U', 'I', '\n'};
    REQUIRE(box.write(line, sizeof line));
    REQUIRE(box.take(command, generation));
    CHECK(box.generation() == generation);
    box.reset();
    CHECK(box.generation() != generation);
}
