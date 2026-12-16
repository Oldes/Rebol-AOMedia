Rebol [
	Title:   "Rebol/AOMedia extension CI test"
	Needs:   3.22.5
	Purpose: {
		Exercises the extension's whole surface - the encoder, its options,
		its handle's fields, and every way the commands can refuse a call.

		There is no AV1 decoder in the extension, so the encoded streams are
		checked by their structure: the OBUs (open bitstream units) they are
		made of.

		Usage:
			r3 ci-test.r3            ;; full run
			r3 ci-test.r3 --quick    ;; skips the recycle loop

		Writes %video.obu into the current directory, to be checked visually
		(e.g. `ffplay video.obu`).

		Exits with 1 if any assertion failed, so it can gate CI.
	}
]

print ["Running test on Rebol build:" mold to-block system/build]
system/options/quiet: false
system/options/log/rebol: 4

if CI?: any [
	"true" = get-env "CI"
	"true" = get-env "GITHUB_ACTIONS"
	"true" = get-env "TRAVIS"
	"true" = get-env "CIRCLECI"
	"true" = get-env "GITLAB_CI"
][
	;; configure modules location for the CI test
	system/options/modules: dirize to-rebol-file any [
		get-env 'REBOL_MODULES_DIR
		what-dir
	]
]

;; Honour an explicit directory outside CI as well, so a local run can be
;; pointed at the build output without pretending to be a CI runner.
if all [not CI?  modules-dir: get-env 'REBOL_MODULES_DIR][
	system/options/modules: dirize to-rebol-file modules-dir
]

aom: import aomedia

print as-yellow "Content of the module..."
? aom

;;=============================================================================
;; Minimal self-contained harness
;;=============================================================================

test-count: 0
fail-count: 0
skip-count: 0
failed: copy []

group: func ["Starts a named group of tests" name [string!]][
	print ajoin [lf as-yellow "== " as-yellow name]
]

;; NOTE: plain `func` with explicit locals - `function` would collect the
;; counter set-words as locals and the totals would never move.
;;
;; A test block must EVALUATE to true; anything else counts as a failure and
;; is printed as the detail, so a check can hand back a string saying what
;; went wrong. Never use `return` inside one - it would return from
;; `--test--` itself and the result would never be counted.
--test--: func [
	"Passes when the code block evaluates to true"
	name [string!]
	code [block!]
	/local result
][
	test-count: test-count + 1
	result: try code
	case [
		error? :result [
			fail-count: fail-count + 1
			append failed name
			print [as-red "[FAIL]" name]
			print [as-red "      " mold/flat :result]
		]
		:result = true [
			print [as-green "[ ok ]" name]
		]
		true [
			fail-count: fail-count + 1
			append failed name
			print [as-red "[FAIL]" name "=>" mold/flat/part :result 60]
		]
	]
	:result
]

--skip--: func ["Counts a test which cannot run here" name [string!]][
	skip-count: skip-count + 1
	print [as-purple "[skip]" name]
]

--rejects--: func [
	"Checks that the code is refused with an error"
	label [string!]
	code  [block!]
][
	--test-- ajoin [label " is refused"] compose/only [error? try (code)]
]

summary: does [
	print ajoin [lf as-yellow "-----------------------------------------------------------------------------"]
	print [
		"tests:" test-count
		as-green ajoin ["passed: " test-count - fail-count - skip-count]
		either fail-count > 0 [as-red ajoin ["failed: " fail-count]][ajoin ["failed: " fail-count]]
		as-purple ajoin ["skipped: " skip-count]
	]
	if fail-count > 0 [
		print as-red ajoin ["^/Failed tests:^/  " mold/flat failed]
	]
	print ""
	quit/return either fail-count > 0 [1][0]
]

;;=============================================================================
;; Options and fixtures
;;=============================================================================

args: system/options/args
quick?: did find args "--quick" ;; skip the recycle loop

;; Types of the OBUs of an AV1 low overhead bitstream, in order. libaom
;; always writes the size field. 1 = sequence header, 2 = temporal
;; delimiter (one per temporal unit, i.e. per shown frame), 6 = frame.
obu-types: function [
	"Types of the OBUs of an AV1 low overhead bitstream"
	data [binary!]
][
	out: copy []
	while [not tail? data][
		header: data/1
		data: next data
		if 0 <> (header and 4) [data: next data]          ;; extension byte
		size: 0  shift-by: 0
		until [                                            ;; leb128
			byte: data/1  data: next data
			size: size or shift (byte and 127) shift-by
			shift-by: shift-by + 7
			byte < 128
		]
		append out (shift header -3) and 15
		data: skip data size
	]
	out
]
count-of: func [value block [block!] /local n][
	n: 0
	foreach v block [if v = value [n: n + 1]]
	n
]

;; Settings which make the tests fast.
fast: [cpu-used: 8]

;; A small image with some detail, so the quantizer makes a difference.
make-test-image: function [size [pair!] shift [integer!]][
	img: make image! size
	repeat y size/y [
		repeat x size/x [
			poke img (y - 1 * size/x) + x
				as-color (x * 7 + shift) and 255 (y * 11) and 255 (x * y + shift) and 255
		]
	]
	img
]
frames: reduce [
	make-test-image 64x48 0
	make-test-image 64x48 20
	make-test-image 64x48 40
]

encode-frames: function [config [block!]][
	enc: aom/make-encoder/with 64x48 config
	foreach frame frames [aom/encode-frame enc frame]
	aom/encode-frame enc none
]

;;=============================================================================
group "Module surface"
;;=============================================================================

--test-- "module imported"               [module? aom]
--test-- "make-encoder is a command"     [command? :aom/make-encoder]
--test-- "encode-frame is a command"     [command? :aom/encode-frame]
;; The generated `_init` command resolves the word lists once and is hidden
;; afterwards, so nothing in the module's interface should mention it.
--test-- "the generated _init command is hidden" [none? in aom '_init]
--test-- "the usage constants"           [[0 1 2] = reduce [aom/AOM_USAGE_GOOD_QUALITY aom/AOM_USAGE_REALTIME aom/AOM_USAGE_ALL_INTRA]]
--test-- "the rate control constants"    [[0 1 2 3] = reduce [aom/AOM_VBR aom/AOM_CBR aom/AOM_CQ aom/AOM_Q]]
--test-- "config-options are described"  [block? aom/config-options]

;;=============================================================================
group "Encoding"
;;=============================================================================

--test-- "make-encoder returns a handle" [handle? enc: aom/make-encoder/with 64x48 fast]
--test-- "the handle molds with its size" [did find mold enc "64x48"]
--test-- "the buffer starts empty"       [#{} = enc/buffer]
--test-- "the header is a sequence header" [
	h: enc/header
	all [binary? h  [1] = obu-types h]
]
--rejects-- "setting the buffer"         [enc/buffer: #{00}]
--test-- "a frame is encoded"            [aom/encode-frame enc frames/1]
--test-- "more frames are encoded"       [all [aom/encode-frame enc frames/2  aom/encode-frame enc frames/3]]
--test-- "the stream is finished"        [binary? bin: aom/encode-frame enc none]
--test-- "the result is the buffer"      [bin == enc/buffer]

types: obu-types bin
--test-- "the stream starts with a temporal delimiter" [2 = first types]
--test-- "the stream has a sequence header"            [did find types 1]
--test-- "the stream has a temporal unit per frame" [
	any [3 = count-of 2 types  reform ["OBU types:" mold types]]
]
--test-- "the handle molds as finished" [did find mold enc "finished"]
--rejects-- "a frame after the end"     [aom/encode-frame enc frames/1]
--rejects-- "finishing twice"           [aom/encode-frame enc none]

--test-- "the source images are not modified" [frames/1 = make-test-image 64x48 0]

;;=============================================================================
group "Options"
;;=============================================================================

;; A valid value of every documented option - this also keeps
;; `config-options` in step with the words the C side knows.
option-values: #[
	usage: 0  rate-control: 0  constant-quality: 30  cpu-used: 8
	g_usage: 0  g_threads: 2  g_profile: 0  g_bit_depth: 8  g_input_bit_depth: 8
	g_timebase_num: 1  g_timebase_den: 30  g_error_resilient: 0  g_pass: 0
	g_lag_in_frames: 0
	rc_dropframe_thresh: 0  rc_resize_mode: 0  rc_resize_denominator: 8
	rc_resize_kf_denominator: 8  rc_superres_mode: 0  rc_superres_denominator: 8
	rc_superres_kf_denominator: 8  rc_superres_qthresh: 63  rc_superres_kf_qthresh: 63
	rc_end_usage: 0  rc_target_bitrate: 256  rc_min_quantizer: 4  rc_max_quantizer: 56
	rc_undershoot_pct: 50  rc_overshoot_pct: 50  rc_buf_sz: 6000
	rc_buf_initial_sz: 4000  rc_buf_optimal_sz: 5000  rc_2pass_vbr_bias_pct: 50
	rc_2pass_vbr_minsection_pct: 0  rc_2pass_vbr_maxsection_pct: 2000
	fwd_kf_enabled: 0  kf_mode: 1  kf_min_dist: 0  kf_max_dist: 120
	sframe_dist: 0  sframe_mode: 0  large_scale_tile: 0  monochrome: 0
]
foreach [name type description] aom/config-options [
	name:  to word! name
	value: select option-values name
	--test-- ajoin ["option " name " is accepted"] compose/deep [
		any [
			all [
				integer? (value)
				handle? aom/make-encoder/with 64x48 [(to set-word! name) (value)]
			]
			"no test value"
		]
	]
]

--rejects-- "an unknown option"            [aom/make-encoder/with 64x48 [nonsense: 1]]
--rejects-- "a handle field as an option"  [aom/make-encoder/with 64x48 [buffer: 1]]
--rejects-- "a value of a wrong type"      [aom/make-encoder/with 64x48 [cpu-used: "8"]]
--rejects-- "a decimal value"              [aom/make-encoder/with 64x48 [cpu-used: 8.0]]
--rejects-- "a negative value"             [aom/make-encoder/with 64x48 [cpu-used: -1]]
--rejects-- "an option without a value"    [aom/make-encoder/with 64x48 [cpu-used]]
--rejects-- "a size of zero"               [aom/make-encoder 0x48]
--test-- "a refused option is an invalid-arg error" [
	e: try [aom/make-encoder/with 64x48 [nonsense: 1]]
	all [error? e  e/id = 'invalid-arg]
]
--test-- "options are resolved" [
	n: 8
	handle? aom/make-encoder/with 64x48 [cpu-used: n]
]

--test-- "the realtime usage encodes" [
	bin: encode-frames [usage: aom/AOM_USAGE_REALTIME  cpu-used: 10]
	3 = count-of 2 obu-types bin
]
--test-- "the all-intra usage encodes" [
	bin: encode-frames [usage: aom/AOM_USAGE_ALL_INTRA  cpu-used: 9]
	3 = count-of 2 obu-types bin
]
--test-- "a lower quantizer makes a bigger stream" [
	a: encode-frames [constant-quality: 10  cpu-used: 8]
	b: encode-frames [constant-quality: 50  cpu-used: 8]
	any [(length? a) > length? b  reform ["q10:" length? a "q50:" length? b]]
]

;;=============================================================================
group "Encoding into a file"
;;=============================================================================

attempt [delete %test.obu]
--test-- "make-encoder/file returns a handle" [
	handle? enc: aom/make-encoder/with/file 64x48 fast %test.obu
]
--test-- "the handle molds as a file encoder" [did find mold enc "(file)"]
--test-- "there is no buffer"              [none? enc/buffer]
--test-- "frames are encoded into the file" [
	all [aom/encode-frame enc frames/1  aom/encode-frame enc frames/2  aom/encode-frame enc frames/3]
]
--test-- "finishing returns true"           [true = aom/encode-frame enc none]
--test-- "the file has a temporal unit per frame" [
	3 = count-of 2 obu-types read %test.obu
]
--test-- "the file has the same stream as the buffer" [
	(read %test.obu) == encode-frames fast
]
--rejects-- "a frame after the end"         [aom/encode-frame enc frames/1]
--rejects-- "finishing twice"               [aom/encode-frame enc none]
--test-- "an existing file is overwritten" [
	write %test.obu "old content"
	enc: aom/make-encoder/with/file 64x48 fast %test.obu
	aom/encode-frame enc frames/1
	aom/encode-frame enc none
	1 = count-of 2 obu-types read %test.obu
]
--test-- "a file which cannot be opened is an access error" [
	e: try [aom/make-encoder/file 64x48 %no-such-dir/test.obu]
	all [error? e  e/type = 'access]
]
--test-- "an unfinished file encoder may be released" [
	enc: aom/make-encoder/with/file 64x48 fast %test.obu
	aom/encode-frame enc frames/1
	release enc
	recycle
	did exists? %test.obu
]
delete %test.obu

;;=============================================================================
group "Invalid input"
;;=============================================================================

enc: aom/make-encoder/with 64x48 fast
--rejects-- "a frame of another size"   [aom/encode-frame enc make image! 32x32]
--test-- "the encoder still works after a refused frame" [aom/encode-frame enc frames/1]
--rejects-- "a handle of another type"  [aom/encode-frame binary #{} none]
enc: aom/make-encoder/with 64x48 fast
release enc
--rejects-- "a released encoder"        [aom/encode-frame enc frames/1]

;;=============================================================================
group "Repeated use and recycling"
;;=============================================================================

either quick? [
	--skip-- "20 encoders with a recycle between them (--quick)"
][
	--test-- "20 encoders with a recycle between them" [
		loop 20 [
			enc: aom/make-encoder/with 64x48 fast
			aom/encode-frame enc frames/1
			aom/encode-frame enc none
			recycle
		]
		true
	]
]

;;=============================================================================
group "Video for a visual check"
;;=============================================================================

;; A colour square moving in a circle over a gradient - saved as %video.obu,
;; to be played e.g. with `ffplay video.obu`. Made with Rebol/Core image
;; operations only: the background is drawn pixel by pixel once, and every
;; frame is its copy with the square put in with `change`.

video-size:   160x96
video-frames: 48

background: make image! video-size
repeat y video-size/y [
	repeat x video-size/x [
		poke background (y - 1 * video-size/x) + x
			as-color to integer! x * 1.5 to integer! y * 2.5 128
	]
]
square: make image! reduce [24x24 255.200.0]

enc: aom/make-encoder/with video-size [cpu-used: 6  g_timebase_num: 1  g_timebase_den: 24]
--test-- "the video frames are encoded" [
	ok: true
	repeat i video-frames [
		a: 2.0 * pi * (i - 1) / video-frames
		frame: copy background
		pos: as-pair
			to integer! 68.0 + (50.0 * cos a)
			to integer! 36.0 + (28.0 * sin a)
		change atz frame pos square
		unless aom/encode-frame enc frame [ok: false]
	]
	ok
]
--test-- "the video is finished" [binary? video: aom/encode-frame enc none]
--test-- "the video has a temporal unit per frame" [
	video-frames = count-of 2 obu-types video
]

write %video.obu video
print as-yellow "Saved for a visual check:"
print ["   " to-local-file clean-path %video.obu ajoin ["(" length? video " bytes)"]]

summary
