//
// Created by Ronak Gothi on 12/09/26.
//
#pragma once

#include <Arduino.h>
#include <api_types.h>
#include <esp_system.h>

ApiDisplayInputs createApiHeaders();

// esp_reset_reason_t name, e.g. "ESP_RST_BROWNOUT"; a reason this list doesn't know is sent as its number.
String resetReasonName(esp_reset_reason_t reason);
