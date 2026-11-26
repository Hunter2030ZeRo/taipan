#pragma once
namespace native {
inline int calculate(int value) { return value * 2; }
inline double real(double value) noexcept { return value + 0.5; }
inline int overloaded(int value) { return value; }
inline double overloaded(double value) { return value; }
inline int throws() { throw 3; }
}
