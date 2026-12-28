/* Generated for the OHOS port.
 *
 * Upstream produces this with a host program that reads the data files and reports their Unicode
 * version.  This machine has no host C compiler, so the value is stated directly -- and it has to
 * match `gen.tab/unidata/ReadMe.txt`, which says:
 *
 *     This directory contains final data files for version 18.0.0 of the
 *     Unicode Character Database.
 *
 * It was first written as 15.0.0, which was simply wrong: nothing had been read to establish it.
 * `native/probe/fribidi_checks.cpp` prints this string, so the port was reporting a Unicode version
 * that none of its lookup tables were built from.  That is the worst shape of wrong for a version
 * constant -- it turns a stale number into what looks like a behavioural difference.
 *
 * **Change this together with the data files in gen.tab/unidata.**  The tables in
 * `arabic-shaping.tab.i`, `bidi-type.tab.i`, `brackets*.tab.i`, `joining-type.tab.i` and
 * `mirroring.tab.i` are all generated from that data, so the two cannot drift apart without one of
 * them lying.
 */
#ifndef FRIBIDI_UNICODE_VERSION_H
#define FRIBIDI_UNICODE_VERSION_H

#define FRIBIDI_UNICODE_VERSION "18.0.0"
#define FRIBIDI_UNICODE_MAJOR_VERSION 18
#define FRIBIDI_UNICODE_MINOR_VERSION 0
#define FRIBIDI_UNICODE_MICRO_VERSION 0

#endif /* FRIBIDI_UNICODE_VERSION_H */
