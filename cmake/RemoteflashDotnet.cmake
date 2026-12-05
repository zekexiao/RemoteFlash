# Resolve the .NET SDK used to publish relay/master and to run its tests.
#
# PATH is searched first: find_program HINTS win over PATH, so a leftover
# %USERPROFILE%\.dotnet from an older install would otherwise be preferred over
# the SDK that `dotnet` on PATH resolves to (scoop, the .NET installer, CI).
# DOTNET_ROOT and the per-user install are only fallbacks for shells where the
# SDK is not on PATH. A cached path that no longer exists - the usual state
# after reinstalling the SDK - is dropped so the next configure picks the new
# one up instead of failing inside MSBuild.
#
# Defines DOTNET_EXECUTABLE and REMOTEFLASH_DOTNET_ENV, the `cmake -E env`
# prefix that keeps a pinned MSBuildSDKsPath from loading one SDK's targets
# with another SDK's task assemblies (MSB4062). `cmake -E env --unset` needs
# CMake 3.25; older versions run the command without the scrub.
if(DEFINED DOTNET_EXECUTABLE AND NOT EXISTS "${DOTNET_EXECUTABLE}")
  message(STATUS "cached DOTNET_EXECUTABLE no longer exists: ${DOTNET_EXECUTABLE}")
  unset(DOTNET_EXECUTABLE CACHE)
  unset(DOTNET_EXECUTABLE)
endif()
if(NOT DOTNET_EXECUTABLE)
  find_program(DOTNET_EXECUTABLE dotnet)
endif()
if(NOT DOTNET_EXECUTABLE)
  find_program(DOTNET_EXECUTABLE dotnet
               HINTS "$ENV{DOTNET_ROOT}" "$ENV{USERPROFILE}/.dotnet"
               NO_DEFAULT_PATH)
endif()
if(NOT DOTNET_EXECUTABLE)
  message(FATAL_ERROR "The .NET 11 SDK is required to build remoteflash_master; install dotnet or set REMOTEFLASH_BUILD_MASTER=OFF")
endif()

# Fail at configure time rather than with an MSBuild task load error: a dotnet
# that cannot report its version cannot publish.
execute_process(COMMAND "${DOTNET_EXECUTABLE}" --version
                RESULT_VARIABLE REMOTEFLASH_DOTNET_VERSION_RESULT
                OUTPUT_VARIABLE REMOTEFLASH_DOTNET_VERSION
                ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT REMOTEFLASH_DOTNET_VERSION_RESULT EQUAL 0)
  message(FATAL_ERROR "${DOTNET_EXECUTABLE} --version failed (${REMOTEFLASH_DOTNET_VERSION_RESULT}); reinstall the .NET 11 SDK")
endif()
message(STATUS "using dotnet ${REMOTEFLASH_DOTNET_VERSION} (${DOTNET_EXECUTABLE})")

if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.25)
  set(REMOTEFLASH_DOTNET_ENV ${CMAKE_COMMAND} -E env --unset=MSBuildSDKsPath)
else()
  set(REMOTEFLASH_DOTNET_ENV ${CMAKE_COMMAND} -E env)
endif()
