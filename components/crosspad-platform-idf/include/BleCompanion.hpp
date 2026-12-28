#pragma once
#include <cstddef>
#include <cstdint>
namespace crosspad {
// Fills `reply` and returns true, or returns false to be called again with the
// same command on the next poll. `connection` differs for every connection.
using BleCompanionHandler = bool (*)(const char *command, uint32_t connection, char *reply, size_t capacity);
// Execute on the main command task, never in NimBLE's GATT callback.
void bleCompanionPoll(BleCompanionHandler handler);
// Runs on the NimBLE host task the moment a complete command is waiting, so
// the main loop can wake for it instead of noticing on its next periodic pass.
void bleCompanionSetWake(void (*wake)());
// Wake the main loop for a command its handler put off. Any task.
void bleCompanionWake();
// The current connection's number, as the handler gets it. Any task.
uint32_t bleCompanionConnection();
}
