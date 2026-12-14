# Contributing

Use [GitHub issues](https://github.com/Pratzz1202/limit-order-book-simulator/issues)
for questions, bugs and proposed changes. The maintainer reviews issues
and pull requests as time permits. Include the revision, compiler, OS,
command and smallest input that reproduces a problem. Describe the expected
trade, depth or rejection. Remove credentials and restricted market data.

## Before opening a pull request

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DORDERBOOK_WERROR=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
python3 scripts/check_layering.py
```

Use the repository's clang-format style. For a matching change, include
a regression test with an explicit expected result, then compare all
three backends. For an update to a study, include the command, input
hashes, measurement units and a baseline. Report regressions alongside
improvements. See the [replay guide](docs/replay.md) for the input format.

Keep each pull request focused. Explain any change to queue priority,
checkpoint behavior or file formats and provide migration steps where
necessary. The maintainer decides whether to merge after reviewing tests,
compatibility and scope. Contributions are distributed under the
[MIT license](LICENSE).
