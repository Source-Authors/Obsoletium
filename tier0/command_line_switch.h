// Copyright Valve Corporation, All rights reserved.
//
// tier0 internal.

#ifndef SE_TIER0_COMMAND_LINE_SWITCH_H_
#define SE_TIER0_COMMAND_LINE_SWITCH_H_

// dimhotepus: Is the switch (-noassert, ...) on the command line?  Unlike
// CommandLine()->HasParm works at any time, also before CreateCmdLine.
[[nodiscard]] bool HasCommandLineSwitch( const char *name );

#endif  // !SE_TIER0_COMMAND_LINE_SWITCH_H_
