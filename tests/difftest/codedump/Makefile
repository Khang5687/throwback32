# Throwback32 file, GPL-3.0-or-later; see LICENSE.
#
# Builds tb32-codedump for an x86-64 machine: Dynarmic's arm64 emitter as a
# code writer (codedump.cpp), from the patched Dynarmic tree as it stands.
# Run from the repository root; everything goes to build/codedump:
#   make -f tests/difftest/codedump/Makefile -j4

OUT := build/codedump
DYN := third_party/dynarmic
SRC := $(DYN)/src/dynarmic

# Left out: the A64 frontend and its address space, the one file that needs the
# arm64 instruction set to compile, and the exception handler (codedump.cpp has
# its own).
SOURCES := $(filter-out %spin_lock_x64.cpp %disassemble.cpp %/a32_interface.cpp \
    ,$(shell find $(SRC)/common $(SRC)/frontend $(SRC)/ir $(SRC)/backend/arm64 \
    -name '*.cpp' -not -path '*A64*' -not -name 'a64_*')) $(SRC)/frontend/A64/a64_types.cpp \
    $(SRC)/backend/block_range_information.cpp $(DYN)/externals/mcl/src/assert.cpp \
    $(DYN)/externals/fmt/src/format.cc tests/difftest/codedump/codedump.cpp
OBJECTS := $(addprefix $(OUT)/obj/,$(addsuffix .o,$(subst /,_,$(SOURCES))))

FLAGS := -std=c++20 -O1 -w -I$(OUT)/shim -I$(DYN)/src -I$(DYN)/externals/mcl/include \
    -I$(DYN)/externals/oaknut/include -I$(DYN)/externals/fmt/include -I$(DYN)/externals/robin-map/include \
    -Ithird_party/boost -Ithird_party/lz4
SHIMS := $(OUT)/shim/mcl/macro/architecture.hpp $(OUT)/shim/oaknut/code_block.hpp \
    $(OUT)/shim/dynarmic/backend/arm64/code_sync.h

$(OUT)/tb32-codedump: $(OBJECTS) $(OUT)/obj/lz4.o
	$(CXX) -o $@ $^ -lz

# Three headers ask which CPU they run on. The emitter must believe it is on
# arm64, and the instruction-cache flushes (arm64 assembly) must do nothing.
$(OUT)/shim/mcl/macro/architecture.hpp: $(DYN)/externals/mcl/include/mcl/macro/architecture.hpp
	mkdir -p $(@D)
	sed 's/defined(__aarch64__)/1/; s/defined(__x86_64__)/0/; s/defined(__x86_64)/0/' $< > $@
$(OUT)/shim/oaknut/code_block.hpp: $(DYN)/externals/oaknut/include/oaknut/code_block.hpp
	mkdir -p $(@D)
	awk '/void invalidate\(std::uint32_t\* mem/ { print "void invalidate(std::uint32_t*, std::size_t) {}"; skip = 1 } \
	     /void invalidate_all\(\)/ { skip = 0 } !skip' $< > $@

$(OUT)/shim/dynarmic/backend/arm64/code_sync.h: $(SRC)/backend/arm64/code_sync.h
	mkdir -p $(@D)
	sed '/__asm__ volatile/d; s/std::uint64_t ctr;/std::uint64_t ctr = 0;/' $< > $@

$(OUT)/obj/lz4.o: third_party/lz4/lz4.c
	mkdir -p $(@D)
	$(CC) -O1 -c $< -o $@

define COMPILE
$(OUT)/obj/$(subst /,_,$(1)).o: $(1) $(SHIMS)
	@mkdir -p $(OUT)/obj
	$(CXX) $(FLAGS) -MMD -c $(1) -o $$@
endef
$(foreach s,$(SOURCES),$(eval $(call COMPILE,$(s))))
-include $(wildcard $(OUT)/obj/*.d)
