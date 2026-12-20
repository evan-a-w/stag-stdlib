STAG_BUILD ?= ../stag/_build/default/bin/stag_build/main.exe

PORTABLE_TESTS = async_test serialization_test rpc_test

.PHONY: check test native loopback
check:
	$(STAG_BUILD) build
	$(STAG_BUILD) fmt -check

test: check
	$(STAG_BUILD) test $(PORTABLE_TESTS)
	$(STAG_BUILD) test -js $(PORTABLE_TESTS)

native: check loopback
	$(STAG_BUILD) test -compiled $(PORTABLE_TESTS)

loopback:
	mkdir -p _stag
	clang -std=c11 -Wall -Wextra -Werror -c native/driver.c -o _stag/driver.o
	NIX_LDFLAGS="$(CURDIR)/_stag/driver.o $(NIX_LDFLAGS)" $(STAG_BUILD) compile native_check -o _stag/native_check
	cd "$$(mktemp -d _stag/io.XXXXXX)" && timeout 30 ../native_check
