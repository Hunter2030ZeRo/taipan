#pragma once
#include "taipan/tools.hpp"
#include <stdexcept>
#include <string>
#include <string_view>

inline void test_format_cases() {
    auto check = [](std::string_view source, std::string_view expected) {
        const auto formatted = taipan::format_source(source);
        if (formatted != expected) throw std::runtime_error("unexpected formatted source:\n" + formatted);
        if (taipan::format_source(formatted) != formatted) throw std::runtime_error("unstable formatting:\n" + formatted);
    };
    check(" \t\r\n\n", "");
    check("\n# first   \r\n\r\n\n# second\t", "# first\n\n# second\n");
    check("\ndef f()->None:\n  # start\n  if True:\n    print(\"#\")# keep\n"
          "  # outer\n\n\n  print(\n# argument\n    '#'\n  )\n\n",
          "def f() -> None:\n    # start\n    if True:\n        print(\"#\")  # keep\n"
          "    # outer\n\n    print(\n        # argument\n        '#'\n    )\n");
    check("def f(a:i32,p:i32 *)->None:\n  call(\n  x = [1,(2)],\n  y = (a+1),\n"
          "  z=a[\n  0 : (2) : -1],\n  n=(a\n  -a\n  *a\n  &a)\n  )\n"
          "  print(*p,(a+1),[&a,*p],[lambda x:x*2])\n",
          "def f(a: i32, p: i32*) -> None:\n    call(\n        x=[1, (2)],\n        y=(a + 1),\n"
          "        z=a[\n            0:(2):-1],\n        n=(a\n            - a\n            * a\n            & a)\n    )\n"
          "    print(*p, (a + 1), [&a, *p], [lambda x: x * 2])\n");
    check("def f[T:P,comptime N:i64](p:Array[T *,N*2] * *)->None:\n  print(1 .equals(2),1 ._x)\n",
          "def f[T: P, comptime N: i64](p: Array[T*, N * 2]**) -> None:\n    print(1 .equals(2), 1 ._x)\n");
    check("def f(p:i32**)->None:\n  x:i32**=p\n",
          "def f(p: i32**) -> None:\n    x: i32** = p\n");
}
