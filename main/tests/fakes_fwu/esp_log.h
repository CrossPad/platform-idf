#pragma once
/* The arguments are evaluated (they are used on the board too), nothing is printed. */
inline void fake_log(const char*, const char*, ...) {}
#define ESP_LOGE(tag, ...) fake_log(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) fake_log(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) fake_log(tag, __VA_ARGS__)
