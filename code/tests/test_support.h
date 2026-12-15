#pragma once

#include <cmath>

// Helpers for the *_ut.h modules (unit.h's EQUALS compares its arguments unparenthesized).
#define CHECK(cond)       EQUALS(!!(cond), true)
#define CHECK_NOT(cond)   EQUALS(!!(cond), false)
#define NEAR(a, b, eps)   LESSEREQ(std::fabs(static_cast<double>(a) - static_cast<double>(b)), static_cast<double>(eps))
