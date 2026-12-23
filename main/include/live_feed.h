#pragma once

/// Starts the state feed for a computer that follows this CrossPad (SysEx 1F 0C,
/// docs/subsystems/twin-protocol.md). LVGL lock held; later calls do nothing.
void live_feed_start(void);
