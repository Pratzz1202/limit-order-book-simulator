# Use the simulator from C++

Build with CMake 3.16 or newer, a C++20 compiler (Clang or GCC) and thread
support. On Linux, a detected libnuma development library enables optional
NUMA support. Install its development files on the consuming machine too
if the installed static library was built with it.

From the repository root, install a Release build into a local prefix and
build the [separate example](../examples/consumer/main.cpp).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build --prefix "$PWD/build/prefix"
cmake -S examples/consumer -B build/consumer -DCMAKE_PREFIX_PATH="$PWD/build/prefix"
cmake --build build/consumer
./build/consumer/fill_example
```

Expected output is `2 shares at 10005 ticks`. The example links only the
installed target. For your own CMake target named `research`, use

```cmake
find_package(orderbook_simulator CONFIG REQUIRED)
target_link_libraries(research PRIVATE orderbook::orderbook_core)
```

## What the example checks

- A `MatchingEngine` owns one book per symbol. Call `processLine` in feed
  order from a single thread. The [input guide](replay.md) describes the
  text and CSV formats. For parsed messages, call `processEvent`.
- `EventResult::status` reports acceptance. Check `filledQty` separately.
  An accepted market order can leave without a fill.
- The default scale is 100 ticks per dollar. A sell order at $100.05 for
  three shares meets a market buy for two. The resting order has one left.
- `setKeepTrades(true)` retains trades in memory. Leave it off for long
  streams unless the history is needed. `findBook` returns a borrowed
  pointer or null. The engine must outlive any use of that pointer.

Python is optional for the C++ library. Use Python 3.9+ for the standard
library replay tests. For plotting and YAML configurations, use an isolated
environment compatible with the [pinned packages](../requirements.txt),
such as Python 3.12, and run `python3 -m pip install -r requirements.txt`.
