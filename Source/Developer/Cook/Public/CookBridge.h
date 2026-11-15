#pragma once

#include <stdbool.h>
#include <stdint.h>

#if defined(_WIN32)
#define COOK_API __declspec(dllexport)
#else
#define COOK_API __attribute__((visibility("default")))
#endif

extern "C"
{
#include "CookBridge.inl"
}
