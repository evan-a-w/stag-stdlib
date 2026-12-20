# stag-build discovers libraries under the project root. Stage source files
# only, so dependency tests and build caches stay in their own projects.
STAG_BUILD ?= ../stag/_build/default/bin/stag_build/main.exe
LIB_DIRS += $(STDLIB)/async $(STDLIB)/serialization $(STDLIB)/rpc

.PHONY: deps
deps:
	@set -e; for dir in $(LIB_DIRS); do \
	  dest=vendor/$$(basename "$$dir"); mkdir -p "$$dest"; \
	  cp "$$dir"/stag "$$dir"/*.stag "$$dest"/; \
	  for file in "$$dir"/*.stagi "$$dir"/*.mjs; do \
	    if test -f "$$file"; then cp "$$file" "$$dest"/; fi; \
	  done; \
	done
