#
# Base makefile for Linux.
#
# !!!!! Note to future editors !!!!!
#
# before you make changes, make sure you grok:
# 1. the difference between =, :=, +=, and ?=
# 2. how and when this base makefile gets included in the generated makefile(s)
#  ( see http://www.gnu.org/software/make/manual/make.html#Flavors )
#
# Command line prefixes:
#  -	errors are ignored
#  @	command is not printed to stdout before being executed
#  +	command is executed even if Make is invoked in "do not exec" mode
#
# dimhotepus: Reproducible builds.  The toolchain and every flag come from this
# file, the generated makefiles and the .vpc scripts.  Values in the
# environment (CC, CXX, AR, CFLAGS, CXXFLAGS, LDFLAGS, ...) are ignored.  An
# override on purpose goes on the make command line and is reported:
#
#   make CC=... CXX=... AR=...     other compiler (GCC 11+, Clang 14+)
#   make EXTRA_CFLAGS=...          added to C compiles
#   make EXTRA_CXXFLAGS=...        added to C++ compiles
#   make EXTRA_LDFLAGS=...         added to links
#   make LIBSTDCXX=shared          libstdc++ shared (default static)
#   make SIGN_COMMAND="cmd args"   run as "cmd args <file>" on each final binary
#   make NO_PROJECT_DEPS=1         do not build the projects this one depends on
#
# make -e stops with an error: it would let the environment replace the flags.
#
# LINUX_TOOLS_PATH (a directory with cp, ar, ..., for cross builds) is still
# read from the environment, as before: the generated makefiles use it too.
#
# Toolchain: GCC 14 (C++20 coroutines need GCC 11+).  Build x86-64 inside the
# Steam Runtime 4 SDK container and ARM64 inside a Debian 13 one: both have
# GCC 14 and the same glibc.

ifneq "$(LINUX_TOOLS_PATH)" ""
TOOL_PATH = $(LINUX_TOOLS_PATH)/
endif

# Allow redirection to an arbitrary location for the tools we use.
# This helps with cross-compilation by not requiring Linux tools
# to be on the path and possibly overriding Windows tools.
CP = $(TOOL_PATH)cp
CUT = $(TOOL_PATH)cut
DIRNAME = $(TOOL_PATH)dirname
ECHO = $(TOOL_PATH)echo
FGREP = $(TOOL_PATH)fgrep
FIND = $(TOOL_PATH)find
GREP = $(TOOL_PATH)grep
MKDIR = $(TOOL_PATH)mkdir
RM = $(TOOL_PATH)rm
TAIL = $(TOOL_PATH)tail
SHELL = $(TOOL_PATH)bash

# dimhotepus: Was $($(SHELL) uname), the value of a variable named
# "bash uname": always empty, so the Mac check below never fired.
OS := $(shell $(TOOL_PATH)uname)

-include $(SRCROOT)/devtools/steam_def.mak
-include $(SRCROOT)/devtools/sourcesdk_def.mak

ifeq ($(OS),Darwin)
    $(error This file should never be used for Mac - use base.xcconfig)
endif

# dimhotepus: make -e lets the environment replace every variable set here and
# in the generated makefiles (CXXFLAGS, DEFINES, ...): not reproducible.
ifneq ($(findstring e,$(firstword -$(MAKEFLAGS))),)
    $(error make -e is not supported: the environment would replace the build flags.  Set overrides on the make command line)
endif

# dimhotepus: Read below but not always set, so a variable of the same name in
# the environment was taken (warning flags, link flags, extra copies).  The
# command line and the included .mak files still set them.
ENVIRONMENT_IGNORED := STEAM_BRANCH SOURCE_SDK PROFILE_LINKER_FLAG IMPORTLIBRARY \
    PROJECT_DEPENDENCIES NO_PROJECT_DEPS PROJECT_DEPENDENCY_CHAIN
$(foreach name,$(ENVIRONMENT_IGNORED),$(if $(filter environment,$(origin $(name))),$(eval override $(name) :=)))

#############################################################################
# Toolchain and command line overrides
#############################################################################

# Changes the build output: reported below when set on the command line.
NON_DEFAULT_BUILD :=

# GCC major version of the default toolchain.
GCC_MAJOR := 14
# Oldest compilers which build the code base (C++20 coroutines).
GCC_MAJOR_MIN := 11
CLANG_MAJOR_MIN := 14

# dimhotepus: The command line or ours, never the environment.  override beats
# make -e too.
ifeq ($(origin CC),command line)
	NON_DEFAULT_BUILD += CC=$(CC)
else
	override CC := gcc-$(GCC_MAJOR)
endif
ifeq ($(origin CXX),command line)
	NON_DEFAULT_BUILD += CXX=$(CXX)
else
	override CXX := g++-$(GCC_MAJOR)
endif
# D: deterministic archives (no timestamps, owners), same bytes every build.
ifeq ($(origin AR),command line)
	NON_DEFAULT_BUILD += AR=$(AR)
else
	override AR := $(TOOL_PATH)ar crsD
endif

ifeq ($(origin EXTRA_CFLAGS),command line)
	NON_DEFAULT_BUILD += EXTRA_CFLAGS=$(EXTRA_CFLAGS)
else
	override EXTRA_CFLAGS :=
endif
ifeq ($(origin EXTRA_CXXFLAGS),command line)
	NON_DEFAULT_BUILD += EXTRA_CXXFLAGS=$(EXTRA_CXXFLAGS)
else
	override EXTRA_CXXFLAGS :=
endif
ifeq ($(origin EXTRA_LDFLAGS),command line)
	NON_DEFAULT_BUILD += EXTRA_LDFLAGS=$(EXTRA_LDFLAGS)
else
	override EXTRA_LDFLAGS :=
endif

# How libstdc++ is linked: static (default) or shared.
# dimhotepus: libgcc is always shared.  With a copy of its unwinder in every
# module an exception (CThread::Stop) or a thread cancel (CThread::Terminate)
# which passes from one module to another aborts the process.
ifeq ($(origin LIBSTDCXX),command line)
	NON_DEFAULT_BUILD += LIBSTDCXX=$(LIBSTDCXX)
else
	override LIBSTDCXX := static
endif
ifeq ($(LIBSTDCXX),static)
	STDLIB_LDFLAGS = -static-libstdc++ -shared-libgcc
else ifeq ($(LIBSTDCXX),shared)
	STDLIB_LDFLAGS = -shared-libgcc
else
    $(error LIBSTDCXX is "$(LIBSTDCXX)", must be static or shared)
endif

# Signs final binaries when set (release builds): "$(SIGN_COMMAND) <file>".
# Does not change what is compiled, so it is not reported.
ifneq ($(origin SIGN_COMMAND),command line)
	override SIGN_COMMAND :=
endif
SIGN_FILE = $(if $(SIGN_COMMAND),$(SIGN_COMMAND),true)

# dimhotepus: The projects this one depends on (PROJECT_DEPENDENCIES: their
# makefiles, relative to this one, from vpc) are built first when this
# makefile runs on its own: one after another, each with all the jobs, then
# this project.  A dependency's makefile builds its own dependencies the same
# way, so they come first and no project is built by two makes at once.  The
# master makefile orders the projects itself and passes NO_PROJECT_DEPS=1.
# PROJECT_DEPENDENCY_CHAIN: the makefiles on the way here (real paths, also
# through symbolic links), a cycle stops.
THIS_PROJECT_MAKEFILE := $(realpath $(firstword $(MAKEFILE_LIST)))
ifneq ($(filter $(THIS_PROJECT_MAKEFILE),$(PROJECT_DEPENDENCY_CHAIN)),)
    $(error Project dependency cycle: $(PROJECT_DEPENDENCY_CHAIN) $(THIS_PROJECT_MAKEFILE))
endif
# Only NO_PROJECT_DEPS=1 skips them (=0 does not), as VALVE_NO_PROJECT_DEPS.
BUILD_PROJECT_DEPENDENCIES := $(if $(filter 1,$(strip $(NO_PROJECT_DEPS))),,$(strip $(PROJECT_DEPENDENCIES)))

# To build with clang: make CC=clang-19 CXX=clang++-19
# dimhotepus: Always from CXX: a CLANG_BUILD in the environment changed the
# flags of a GCC build.
override CLANG_BUILD := $(if $(findstring clang,$(CXX)),1,)

# The compiler must be the pinned one (default) or new enough (command line).
# Cleaning needs no compiler.
CHECK_COMPILER :=
ifeq ($(MAKECMDGOALS),)
	CHECK_COMPILER := 1
endif
ifneq ($(filter-out clean cleanandremove cleantargets,$(MAKECMDGOALS)),)
	CHECK_COMPILER := 1
endif
ifeq ($(CHECK_COMPILER),1)
# -dumpfullversion: "14.2.0" (-dumpversion can be the major only).
COMPILER_VERSION := $(shell $(CXX) -dumpfullversion 2>/dev/null || $(CXX) -dumpversion 2>/dev/null)
COMPILER_MAJOR := $(firstword $(subst ., ,$(COMPILER_VERSION)))
ifeq ($(COMPILER_MAJOR),)
    $(error Compiler "$(CXX)" not found.  Build inside the Steam Runtime 4 SDK container (x86-64) or a Debian 13 one (ARM64), they have g++-$(GCC_MAJOR))
endif
# (Nested directives are indented with spaces: a tab can start a recipe.)
ifneq ($(origin CXX),command line)
    ifneq ($(COMPILER_MAJOR),$(GCC_MAJOR))
        $(error $(CXX) is version $(COMPILER_VERSION), need $(GCC_MAJOR).x)
    endif
else ifeq ($(CLANG_BUILD),1)
    ifneq ($(shell test $(COMPILER_MAJOR) -ge $(CLANG_MAJOR_MIN) && echo ok),ok)
        $(error $(CXX) is Clang $(COMPILER_VERSION), need $(CLANG_MAJOR_MIN)+)
    endif
else
    ifneq ($(shell test $(COMPILER_MAJOR) -ge $(GCC_MAJOR_MIN) && echo ok),ok)
        $(error $(CXX) is GCC $(COMPILER_VERSION), need $(GCC_MAJOR_MIN)+)
    endif
endif
endif

ifneq ($(strip $(NON_DEFAULT_BUILD)),)
    $(warning Non-default build, set on the command line: $(strip $(NON_DEFAULT_BUILD)))
endif

# ccache when installed: same output, faster rebuilds.
CCACHE := $(shell command -v ccache 2>/dev/null)

#############################################################################
# Flags
#############################################################################

# Optimization flags specific to compiler/CFG combination
ifeq ($(CFG), release)
	# With gcc 4.6.3, engine.so went from 7,383,765 to 8,429,109 when building with -O3.
	#  There also was no speed difference running at 1280x1024. May 2012, mikesart.
	#  tonyp: The size increase was likely caused by -finline-functions and -fipa-cp-clone getting switched on with -O3.
	# -fno-omit-frame-pointer: need this for stack traces with perf.
	OptimizerLevel_CompilerSpecific = -O2 -fno-strict-aliasing -ffast-math -fno-omit-frame-pointer -ftree-vectorize
    # dimhotepus: GCC only, Clang ignored -funswitch-loops with a warning.
    ifneq ($(CLANG_BUILD),1)
		OptimizerLevel_CompilerSpecific += -fpredictive-commoning -funswitch-loops
    endif
else
	OptimizerLevel_CompilerSpecific = -O0
	#-O1 -finline-functions
endif

# dimhotepus: The language standards are pinned, compiler defaults change
# (GCC 15 compiles C as C23).  C++20 for coroutines, as on Windows.
C_STANDARD_FLAGS = -std=gnu17
BASE_CXXFLAGS = -std=c++20

# dimhotepus: CPU baselines.  linux32 is gone: the Steam Runtime 4 has no 32 bit
# libraries.
ifeq ($(TARGET_PLATFORM),linux64)
	# core2 = x86-64 + SSE3 + SSSE3.
	ARCH_FLAGS = -march=core2 -mtune=core2
else ifeq ($(TARGET_PLATFORM),linuxarm64)
	ARCH_FLAGS = -march=armv8-a
else
    $(error TARGET_PLATFORM "$(TARGET_PLATFORM)" is not supported, only linux64 and linuxarm64)
endif

# dimhotepus: Was only in CFLAGS, which C++ compiles do not use.
ifeq "$(BufferSecurityCheck)" "No"
	STACK_PROTECTOR = -fno-stack-protector
else
	STACK_PROTECTOR = -fstack-protector-strong
endif

# CPPFLAGS == "c/c++ *preprocessor* flags" - not "cee-plus-plus flags"
CPPFLAGS = $(DEFINES) $(addprefix -I, $(abspath $(INCLUDEDIRS) ))
# dimhotepus: -fPIC: shared objects need position independent code on x86-64
# and ARM64, and static libraries are linked into them.
BASE_CFLAGS = $(ARCH_FLAGS) $(CPPFLAGS) $(WARN_FLAGS) -fPIC -fvisibility=$(SymbolVisibility) $(OptimizerLevel) $(STACK_PROTECTOR) -pipe $(GCC_ExtraCompilerFlags) -Usprintf -Ustrncpy -UPROTECTED_THINGS_ENABLE
# Additional CXXFLAGS when compiling PCH files
PCH_CXXFLAGS =

# Compiler specific flags
ifeq ($(CLANG_BUILD),1)
	# Needed for older versions of clang (newer versions are compatible with gcc syntax)
	PCH_CXXFLAGS += -emit-pch
else
	# GCC specific - better PCH behavior w/ccache and better debugging information
	BASE_CFLAGS += -fpch-preprocess -fvar-tracking-assignments
endif

DEFINES += -DVPROF_LEVEL=1 -DGNUC -DNO_HOOK_MALLOC

# Final CFLAGS/CXXFLAGS
CFLAGS = $(BASE_CFLAGS) $(C_STANDARD_FLAGS) $(EXTRA_CFLAGS)
CXXFLAGS = $(BASE_CFLAGS) $(BASE_CXXFLAGS) $(EXTRA_CXXFLAGS)
LDFLAGS = $(ARCH_FLAGS) $(GCC_ExtraLinkerFlags) $(OptimizerLevel) $(EXTRA_LDFLAGS)
GENDEP_CXXFLAGS = -MMD -MP -MF $(patsubst %.gch,%.P,$(@:.o=.P)) -MT $@
MAP_FLAGS =
Srv_GAMEOUTPUTFILE =
COPY_DLL_TO_SRV = 0

# We should always specify -Wl,--build-id, as documented at:
# http://linux.die.net/man/1/ld and http://fedoraproject.org/wiki/Releases/FeatureBuildId.http://fedoraproject.org/wiki/Releases/FeatureBuildId
LDFLAGS += -Wl,--build-id

# - pch_defines,time_macros,file_macro needed for precompiled headers to be beneficial. See additional ".defines" wrapper
#   for PCH below to prevent this from biting us (in theory)
# - include_file_ctime/mtime causes re-generated but identical headers, like protobuf, to cause a cache miss. I couldn't
#   find the justification for this setting being on by default, perhaps to not waste time preprocessing the files?
#   Let's find out the painful way.
export CCACHE_SLOPPINESS := $(CCACHE_SLOPPINESS),time_macros,file_macro,include_file_ctime,include_file_mtime,pch_defines
# Needed for clang to take advantage of PCH, we include the PCH in the
# source files and clang doesn't support -fpch-preprocess properly
ifeq ($(CLANG_BUILD),1)
	export CCACHE_CPP2 = 1
endif

# dimhotepus: The C++ driver links, it adds libstdc++ (see LIBSTDCXX).
LINK = $(CXX)

ifeq ($(STEAM_BRANCH),1)
	WARN_FLAGS = -Wall -Wextra -Wshadow -Wno-invalid-offsetof
else
	WARN_FLAGS = -Wall -Wno-invalid-offsetof -Wno-multichar -Wno-overloaded-virtual
	WARN_FLAGS += -Wno-write-strings
	WARN_FLAGS += -Wno-unused-variable
	WARN_FLAGS += -Wno-unused-function
	# Additional warnings to -Wall
	WARN_FLAGS += -Winvalid-pch -Wswitch
endif

ifeq ($(CLANG_BUILD),1)
	# Clang specific flags
	WARN_FLAGS += -Wno-unused-const-variable -Wno-unused-local-typedef
else
	WARN_FLAGS += -Wno-unused-result
	WARN_FLAGS += -Wno-unused-but-set-variable
endif

WARN_FLAGS += -Wno-unknown-pragmas -Wno-unused-parameter -Wno-unused-value
WARN_FLAGS += -Wno-invalid-offsetof -Wno-float-equal -Wno-reorder -Werror=return-type
WARN_FLAGS += -fdiagnostics-show-option -Wformat -Wformat-security

GEN_SYM = $(SRCROOT)/devtools/gendbg.sh
ifeq ($(CFG),release)
	STRIP = strip -x -S
#	CFLAGS += -ffunction-sections -fdata-sections
#	LDFLAGS += -Wl,--gc-sections -Wl,--print-gc-sections
else
	STRIP = true
endif

ifeq ($(SOURCE_SDK), 1)
	Srv_GAMEOUTPUTFILE := $(GAMEOUTPUTFILE:.so=_srv.so)
	COPY_DLL_TO_SRV := 1
endif

LINK_MAP_FLAGS = -Wl,-Map,$(@:.so=).map

# dimhotepus: Binaries run without LD_LIBRARY_PATH.  Each one finds the
# libraries next to it and in the engine bin directory through its RUNPATH.
# $ORIGIN is the binary's directory at run time, so the path is relative, the
# same on every machine.  RUNPATH, not RPATH: LD_LIBRARY_PATH still wins (handy
# for debugging), system directories come after.  The engine bin directory is
# the default $OUTBINDIR of source_dll_posix_base.vpc.  Examples:
#   game/bin/libtier0.so    $ORIGIN
#   game/hl2_linux          $ORIGIN:$ORIGIN/bin
#   game/hl2/bin/client.so  $ORIGIN:$ORIGIN/../../bin
ENGINE_BIN_DIR = $(abspath $(SRCROOT)/../game/bin)
INSTALL_DIR = $(abspath $(dir $(if $(GAMEOUTPUTFILE),$(GAMEOUTPUTFILE),$(OUTPUTFILE))))
RUNPATH_TO_ENGINE_BIN = $(shell realpath -m --relative-to=$(INSTALL_DIR) $(ENGINE_BIN_DIR))
RUNPATH_LDFLAGS = -Wl,--enable-new-dtags -Wl,-rpath,'$$ORIGIN$(if $(filter .,$(RUNPATH_TO_ENGINE_BIN)),,:$$ORIGIN/$(RUNPATH_TO_ENGINE_BIN))'

SHLIBLDFLAGS = -shared $(LDFLAGS) $(RUNPATH_LDFLAGS) -Wl,--no-undefined

# dimhotepus: The --wrap list for tier1/pathmatch.cpp comes from
# source_posix_base.vpc ($GCC_ExtraLinkerFlags), it was here twice.
LIB_START_EXE = -Wl,--start-group
LIB_END_EXE = -Wl,--end-group $(STDLIB_LDFLAGS) -lm -ldl -lpthread

LIB_START_SHLIB = -Wl,--start-group
LIB_END_SHLIB = -Wl,--end-group $(STDLIB_LDFLAGS) -lm -ldl -lpthread -Wl,--version-script=$(SRCROOT)/devtools/version_script.linux.txt

#
# Profile-directed optimizations.
# Note: Last time these were tested 3/5/08, it actually slowed down the server benchmark by 5%!
#
# First, uncomment these, build, and test. It will generate .gcda and .gcno files where the .o files are.
# PROFILE_LINKER_FLAG=-fprofile-arcs
# PROFILE_COMPILER_FLAG=-fprofile-arcs
#
# Then, comment the above flags out again and rebuild with this flag uncommented:
# PROFILE_COMPILER_FLAG=-fprofile-use
#

#############################################################################
# The compiler command lne for each src code file to compile
#############################################################################

OBJ_DIR = ./obj_$(NAME)_$(TARGET_PLATFORM)$(TARGET_PLATFORM_EXT)/$(CFG)
CPP_TO_OBJ = $(CPPFILES:.cpp=.o)
CXX_TO_OBJ = $(CPP_TO_OBJ:.cxx=.o)
CC_TO_OBJ = $(CXX_TO_OBJ:.cc=.o)
MM_TO_OBJ = $(CC_TO_OBJ:.mm=.o)
C_TO_OBJ = $(MM_TO_OBJ:.c=.o)
OBJS = $(addprefix $(OBJ_DIR)/, $(notdir $(C_TO_OBJ)))

ifeq ($(MAKE_VERBOSE),1)
	QUIET_PREFIX =
	QUIET_ECHO_POSTFIX =
else
	QUIET_PREFIX = @
	QUIET_ECHO_POSTFIX = > /dev/null
endif

ifeq ($(MAKE_CC_VERBOSE),1)
# override: CC was set with it above.
override CC += -v
endif

ifeq ($(CONFTYPE),lib)
  LIB_File = $(OUTPUTFILE)
endif

ifeq ($(CONFTYPE),dll)
  SO_File = $(OUTPUTFILE)
endif

ifeq ($(CONFTYPE),exe)
  EXE_File = $(OUTPUTFILE)
endif

# we generate dependencies as a side-effect of compilation now
GEN_DEP_FILE=

PRE_COMPILE_FILE =

POST_COMPILE_FILE =

ifeq ($(CLANG_BUILD),1)
	# https://bugzilla.samba.org/show_bug.cgi?id=11251

	# ccache bug 11251: Clang PCH files always have the timestamps of their deps baked in, so if
	# make thinks a file needs to be rebuilt, ccache pulling an older one from cache will cause
	# an error.

	# Unfortunately, this means any touching of headers in PCH files will cause it to be rebuilt
	# and all files using that PCH to cache-miss.

	# One specific case we could fix is otherwise-no-op *clean* builds missing the cache: We
	# could use a similar trick to the the CCACHE_EXTRAFILES hack used below to bake timestamps
	# into the PCH, so that at least clean builds could pull a PCH from cache.
	PCH_CXX = CCACHE_DISABLE=1 $(CCACHE) $(CXX)
	# Newer clang supports the -include $PCH_FILE syntax for finding the associated GCH, but for compatibility with
	# older versions we'll use the more explicit -include-pch option
	INCLUDE_PCH_FILE = -include-pch $(TARGET_PCH_FILE).gch
else
	PCH_CXX = $(CCACHE) $(CXX)
	INCLUDE_PCH_FILE = -include $(abspath $(TARGET_PCH_FILE))
endif

COMPILE_FILE_BASE = \
	mkdir -p $(OBJ_DIR) && \
	$(CCACHE) $(CXX) $(CXXFLAGS) $(GENDEP_CXXFLAGS) -o $@ -c $<

COMPILE_FILE = \
	$(QUIET_PREFIX) echo "---- $(lastword $(subst /, ,$<)) ----"; \
	$(COMPILE_FILE_BASE)

COMPILE_FILE_WITH_PCH = \
	$(QUIET_PREFIX) \
	echo "-P-- $(lastword $(subst /, ,$<)) ----"; \
	$(COMPILE_FILE_BASE) $(INCLUDE_PCH_FILE)

# dimhotepus: Files compiled as C ($CompileAs "Compile as C Code (/TC)").  vpc
# uses these, they were missing: such files compiled to nothing.  The C++ PCH
# can not be used in C, a C file which would use it compiles without.
COMPILE_FILE_C = \
	$(QUIET_PREFIX) echo "---- $(lastword $(subst /, ,$<)) [C] ----"; \
	mkdir -p $(OBJ_DIR) && \
	$(CCACHE) $(CC) $(CFLAGS) $(GENDEP_CXXFLAGS) -o $@ -c $<

COMPILE_FILE_WITH_PCH_C = $(COMPILE_FILE_C)

# Compile for PCH - the VPC code handles the deps for these.
#
# Because we set CCACHE_SLOPPINESS=pch_defines (or ccache would recompile it every time), we'll miss define-only
# changes in dep files. As a dirty workaround, when we compile a PCH file, first run with
# { -E -dM -o $@.defines } to build a file that represents all of the defines in that file, then pass that
# .defines to CCACHE_EXTRAFILES for the real compile.
#
# This allows ccache to properly re-compile when defines change, so we can still cache PCH files (except for
# clang, see PCH_CXX definition above). This is a huge compile speedup for clean builds and other changes that
# don't affect the preprocessed result of the PCH.
#
# Adding to the fun things-that-break-ccache list, -gsplit-dwarf on PCH compiles -> 100% miss rate (and thus
# 100% miss on all files using it
PCH_FINAL_CXXFLAGS = $(filter-out -gsplit-dwarf,$(CXXFLAGS) $(GENDEP_CXXFLAGS) $(PCH_CXXFLAGS))
COMPILE_PCH = \
	$(QUIET_PREFIX) echo "---- $(lastword $(subst /, ,$<)) [PCH] ----";\
	mkdir -p $(OBJ_DIR) && \
	$(PCH_CXX) $(PCH_FINAL_CXXFLAGS) -x c++-header -E -dM -o $@.defines $< && \
	CCACHE_EXTRAFILES=$@.defines $(PCH_CXX) $(PCH_FINAL_CXXFLAGS) -x c++-header -o $@ -c $<

ifneq "$(BUILD_PROJECT_DEPENDENCIES)" ""
# The projects this one depends on, one after another, then this project:
# this makefile again, without them (see PROJECT_DEPENDENCIES above).
all:
	$(QUIET_PREFIX) set -e; for dependency in $(BUILD_PROJECT_DEPENDENCIES); do \
		$(MAKE) -C "$$(dirname "$$dependency")" -f "$$(basename "$$dependency")" all \
			PROJECT_DEPENDENCY_CHAIN="$(strip $(PROJECT_DEPENDENCY_CHAIN) $(THIS_PROJECT_MAKEFILE))"; \
	done
	$(QUIET_PREFIX) $(MAKE) -f $(THIS_PROJECT_MAKEFILE) NO_PROJECT_DEPS=1 all
else ifneq "$(GAMEOUTPUTFILE)" ""
all: $(OTHER_DEPENDENCIES) $(OBJS) $(GAMEOUTPUTFILE)
	@echo $(GAMEOUTPUTFILE) $(QUIET_ECHO_POSTFIX)
else
all: $(OTHER_DEPENDENCIES) $(OBJS) $(OUTPUTFILE)
	@echo $(OUTPUTFILE) $(QUIET_ECHO_POSTFIX)
endif

.PHONY: clean cleantargets cleanandremove rebuild relink RemoveOutputFile SingleFile


rebuild :
	$(MAKE) -f $(firstword $(MAKEFILE_LIST)) cleanandremove
	$(MAKE) -f $(firstword $(MAKEFILE_LIST))


# Use the relink target to force to relink the project.
relink: RemoveOutputFile all

RemoveOutputFile:
	rm -f $(OUTPUTFILE)


# This rule is so you can say "make SingleFile SingleFilename=/home/myname/valve_main/src/engine/language.cpp" and have it only build that file.
# It basically just translates the full filename to create a dependency on the appropriate .o file so it'll build that.
SingleFile : RemoveSingleFile $(OBJ_DIR)/$(basename $(notdir $(SingleFilename))).o
	@echo ""

RemoveSingleFile:
	$(QUIET_PREFIX) rm -f $(OBJ_DIR)/$(basename $(notdir $(SingleFilename))).o

# dimhotepus: Perforce auto-checkout and revert of outputs removed.  clean
# removes the intermediate files, the outputs in OBJ_DIR with them.
clean:
ifneq "$(OBJ_DIR)" ""
	$(QUIET_PREFIX) echo "rm -rf $(OBJ_DIR)"
	$(QUIET_PREFIX) rm -rf $(OBJ_DIR)
endif
ifneq "$(OTHER_DEPENDENCIES)" ""
	$(QUIET_PREFIX) echo "rm -f $(OTHER_DEPENDENCIES)"
	$(QUIET_PREFIX) rm -f $(OTHER_DEPENDENCIES)
endif


# Also removes the outputs and the files they were installed as.
cleanandremove:
ifneq "$(OBJ_DIR)" ""
	$(QUIET_PREFIX) echo "rm -rf $(OBJ_DIR)"
	$(QUIET_PREFIX) -rm -rf $(OBJ_DIR)
endif
ifneq "$(OUTPUTFILE)" ""
	$(QUIET_PREFIX) echo "rm -f $(OUTPUTFILE) $(OUTPUTFILE)$(SYM_EXT)"
	$(QUIET_PREFIX) -rm -f $(OUTPUTFILE) $(OUTPUTFILE)$(SYM_EXT);
endif
ifneq "$(OTHER_DEPENDENCIES)" ""
	$(QUIET_PREFIX) echo "rm -f $(OTHER_DEPENDENCIES)"
	$(QUIET_PREFIX) -rm -f $(OTHER_DEPENDENCIES)
endif
ifneq "$(GAMEOUTPUTFILE)" ""
	$(QUIET_PREFIX) echo "rm -f $(GAMEOUTPUTFILE) $(GAMEOUTPUTFILE)$(SYM_EXT)"
	$(QUIET_PREFIX) -rm -f $(GAMEOUTPUTFILE) $(GAMEOUTPUTFILE)$(SYM_EXT)
endif


# Removes the final targets so it'll do a relink next time we build.
cleantargets:
ifneq "$(GAMEOUTPUTFILE)" ""
	$(QUIET_PREFIX) echo "rm -f $(GAMEOUTPUTFILE)"
	$(QUIET_PREFIX) -rm -f $(GAMEOUTPUTFILE)
endif
ifneq "$(OUTPUTFILE)" ""
	$(QUIET_PREFIX) echo "rm -f $(OUTPUTFILE)"
	$(QUIET_PREFIX) -rm -f $(OUTPUTFILE)
endif

# dimhotepus: The archive is created anew: ar crs added and replaced members,
# so objects of renamed or deleted sources stayed in it.  Created under a name
# of this shell ($$) and renamed over the old one, as ar does it in place: the
# archive is never missing or half written, also when two builds run at once.
$(LIB_File): $(OTHER_DEPENDENCIES) $(OBJS)
	$(QUIET_PREFIX) tmp=$(LIB_File).$$$$.tmp; $(AR) $$tmp $(OBJS) $(LIBFILES) && mv -f $$tmp $(LIB_File) || { rm -f $$tmp; false; }
	$(SHELL) -c "$(POSTBUILDCOMMAND)"

SO_GameOutputFile = $(GAMEOUTPUTFILE)

# Remove the target before installing a file over it; this prevents existing
# instances of the game from crashing due to the overwrite.
$(GAMEOUTPUTFILE): $(OUTPUTFILE)
	$(QUIET_PREFIX) \
	echo "----" $(QUIET_ECHO_POSTFIX);\
	echo "---- COPYING TO $@ [$(CFG)] ----";\
	echo "----" $(QUIET_ECHO_POSTFIX);
	$(QUIET_PREFIX) -mkdir -p `dirname $(GAMEOUTPUTFILE)` > /dev/null;
	$(QUIET_PREFIX) rm -f $(GAMEOUTPUTFILE) $(QUIET_ECHO_POSTFIX);
	$(QUIET_PREFIX) cp -v $(OUTPUTFILE) $(GAMEOUTPUTFILE) $(QUIET_ECHO_POSTFIX);
	$(QUIET_PREFIX) $(GEN_SYM) $(GAMEOUTPUTFILE);
	$(QUIET_PREFIX) -$(STRIP) $(GAMEOUTPUTFILE);
	$(QUIET_PREFIX) $(SIGN_FILE) $(GAMEOUTPUTFILE);
	$(QUIET_PREFIX) if [ "$(COPY_DLL_TO_SRV)" = "1" ]; then\
		echo "----" $(QUIET_ECHO_POSTFIX);\
		echo "---- COPYING TO $(Srv_GAMEOUTPUTFILE) ----";\
		echo "----" $(QUIET_ECHO_POSTFIX);\
		cp -v $(GAMEOUTPUTFILE) $(Srv_GAMEOUTPUTFILE) $(QUIET_ECHO_POSTFIX);\
		cp -v $(GAMEOUTPUTFILE)$(SYM_EXT) $(Srv_GAMEOUTPUTFILE)$(SYM_EXT) $(QUIET_ECHO_POSTFIX);\
	fi;
	$(QUIET_PREFIX) if [ "$(IMPORTLIBRARY)" != "" ]; then\
		echo "----" $(QUIET_ECHO_POSTFIX);\
		echo "---- COPYING TO IMPORT LIBRARY $(IMPORTLIBRARY) ----";\
		echo "----" $(QUIET_ECHO_POSTFIX);\
		mkdir -p `dirname $(IMPORTLIBRARY)` > /dev/null && \
		cp -v $(OUTPUTFILE) $(IMPORTLIBRARY); \
	fi;


$(SO_File): $(OTHER_DEPENDENCIES) $(OBJS) $(LIBFILENAMES)
	$(QUIET_PREFIX) \
	echo "----" $(QUIET_ECHO_POSTFIX);\
	echo "---- LINKING $@ [$(CFG)] ----";\
	echo "----" $(QUIET_ECHO_POSTFIX);\
	\
	$(LINK) $(LINK_MAP_FLAGS) $(SHLIBLDFLAGS) $(PROFILE_LINKER_FLAG) -o $(OUTPUTFILE) $(LIB_START_SHLIB) $(OBJS) $(LIBFILES) $(SystemLibraries) $(LIB_END_SHLIB);
	$(QUIET_PREFIX) $(SHELL) -c "$(POSTBUILDCOMMAND)"



$(EXE_File) : $(OTHER_DEPENDENCIES) $(OBJS) $(LIBFILENAMES)
	$(QUIET_PREFIX) \
	echo "----" $(QUIET_ECHO_POSTFIX);\
	echo "---- LINKING EXE $@ [$(CFG)] ----";\
	echo "----" $(QUIET_ECHO_POSTFIX);\
	\
	$(LINK) $(LINK_MAP_FLAGS) $(LDFLAGS) $(RUNPATH_LDFLAGS) $(PROFILE_LINKER_FLAG) -o $(OUTPUTFILE) $(LIB_START_EXE) $(OBJS) $(LIBFILES) $(SystemLibraries) $(LIB_END_EXE);
	$(QUIET_PREFIX) $(GEN_SYM) $(OUTPUTFILE);
	$(QUIET_PREFIX) -$(STRIP) $(OUTPUTFILE);
	$(QUIET_PREFIX) $(SIGN_FILE) $(OUTPUTFILE);
	$(QUIET_PREFIX) $(SHELL) -c "$(POSTBUILDCOMMAND)"


tags:
	etags -a -C -o $(SRCROOT)/TAGS *.cpp *.cxx *.h *.hxx
