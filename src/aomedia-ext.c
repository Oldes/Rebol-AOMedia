//   ____  __   __        ______        __
//  / __ \/ /__/ /__ ___ /_  __/__ ____/ /
// / /_/ / / _  / -_|_-<_ / / / -_) __/ _ \
// \____/_/\_,_/\__/___(@)_/  \__/\__/_// /
//  ~~~ oldes.huhuman at gmail.com ~~~ /_/
//
// Project: Rebol/AOMedia extension
// SPDX-License-Identifier: MIT
// =============================================================================
// Entry points of the AOMedia (AV1) extension.
//
//   REB_EXT defined ... standalone aomedia-x64.rebx
//   REB_EXT absent .... compiled into the host
//
// One-time setup lives in Aomedia_Init(), called from the generated `_init`
// command when the module body evaluates - not from the entry points, so
// that `Options: [delay]` can postpone it until the module is imported.
//
// The entry points themselves (RX_Init, RX_Quit, RX_Abi, RX_Call of the
// library build, OS_Init_Ext_Aomedia of the embedded one) are generated
// into gen-aomedia.c.
//

#include "gen-aomedia.h"

// Symbol of the registered AV1Encoder handle type. Declared in the generated
// header (from the spec's `c-header:`), defined here.
REBCNT Handle_AV1Encoder = 0;


// Returns plain TRUE/FALSE, NOT an RXR_* code: RXR_FALSE is 3, which is
// truthy in C. The generated handler raises an error on FALSE, so the
// import fails.
int Aomedia_Init(void) {
	REBHSP spec;

	CLEARS(&spec);
	spec.size     = sizeof(AOMEncoderContext);
	// AV1Encoder_free takes the HOB, not the raw data pointer.
	spec.flags    = HANDLE_REQUIRES_HOB_ON_FREE;
	spec.free     = AV1Encoder_free;
	spec.get_path = AV1Encoder_get_path;
	spec.mold     = AV1Encoder_mold;
	// No setter: both fields are read-only.
	Handle_AV1Encoder = RL_REGISTER_HANDLE_SPEC(cb_cast("AV1Encoder"), &spec, sizeof(spec));
	if (!IS_HANDLE_REGISTERED(Handle_AV1Encoder)) return FALSE;

	return TRUE;
}
