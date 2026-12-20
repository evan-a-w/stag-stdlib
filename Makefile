STAG_BUILD ?= ../stag/_build/default/bin/stag_build/main.exe

.PHONY: check test native
check:
	$(STAG_BUILD) build
	$(STAG_BUILD) fmt -check

test: check
	$(STAG_BUILD) test
	$(STAG_BUILD) test -js

native: check
	$(STAG_BUILD) test -compiled async_test serialization_test rpc_test
