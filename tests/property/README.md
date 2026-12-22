# Property tests

A property test states a rule that must hold for any input and tries it on many
made-up ones. Each one here stands for a bug this project had: the rule is what
the bug broke, so its relatives are caught too.

- C++: every `tests/property/<name>.cpp` is a program, `tb32-prop-<name>`, with
  no list to add it to. It uses `property.h`.
- Kotlin: `forAll` in `app/src/test/java/dev/armbat/Property.kt`, in classes
  named `*PropertyTest`.
- Python: `module_<name>.py` tests the root module's scripts and the phone tools.
  It uses `module_common.py`.
- The translator has its own random tests: `tests/difftest/`.

## Run

```bash
tools/host/run-tests.sh plain prop-format     # one
tools/host/run-tests.sh all                   # every host test, with sanitizers
./gradlew :app:testDebugUnitTest --tests '*PropertyTest'
tests/property/run-module.sh                  # the Python ones
```

A failure prints its seed. `TB32_PROP_SEEDS=<seed>` runs that seed alone and
`TB32_PROP_SEEDS=100001:5000` runs 5000 new ones, in all three languages.

## Write one

1. Say the rule in one sentence. If the only rule is "this input gives this
   output", write a plain test.
2. Take the expected answer from somewhere else than the code under test: the
   host's libc, a slow and simple model, a round trip, two ways to one answer.
3. Aim the input: mostly valid, with one or two things wrong. Noise is refused
   at the first check and tests nothing.
4. Use only the random source you are given. No clock, network or thread timing.
5. Put the bug back and see the test fail. A test that never failed is not
   known to work.
