#!/bin/bash
# test/run.sh <build dir> <cases file> - chains through the stages, byte for byte against
# the way tvheadend unpacks today (the reference programs in this directory, built by
# "make refs"). A line of the cases file:
#   <reference program> <capture> <its arguments> -- [<input>] <stage> [<address>] ...
# or
#   absent <capture> <stage> [<input>]      the probe must find no such stage in it
#   count <capture> <stage> <n> [<input>]   and here exactly n of them
#   side <capture> <arguments of ref-dab> -- [<input>] <chain>   what the last stage has beside
#                                        its stream (the logos of a DAB ensemble) as today, and some
#   found <capture> <stage> <address> [<input>]   the probe must find the stage at an address
#                                        that begins like this (- for the single stream)
# <input> says what the capture is, with the options of decap-run: --gs one of BBFrames,
# --iq=<rate>:<Hz> I/Q samples (and --via-ts: sent through packets first); a TS without.
# Captures and the addresses in them stay outside the project.
B=$1; T=$(mktemp -d); rc=0; n=0
# the options at the start of a chain: into $in, the rest stays in $chain
input_of() { in=; while [ "${chain#--}" != "$chain" ]; do in="$in ${chain%% *}"; chain=${chain#* }; done; }
while read -r ref cap rest; do
  case "$ref" in ''|'#'*) continue;; esac
  if [ "$ref" = absent ]; then          # absent <capture> <stage> [<input>]: the probe finds no such stage
    set -- $rest; n=$((n + 1)); stage=$1; shift
    if $B/decap-run --plugins $B/plugins "$@" --probe "$cap" 2>/dev/null | grep -q "^ *$stage "; then
      echo "FOUND $(basename $cap): a find of $stage, there should be none"; rc=1
    else echo "none  $(basename $cap): no find of $stage"; fi
    continue
  fi
  if [ "$ref" = side ]; then            # side <capture> <ref-dab arguments> -- [<input>] <chain>
    args=${rest%% -- *}; chain=${rest#* -- }; n=$((n + 1)); input_of
    rm -rf $T/new $T/ref; mkdir -p $T/new $T/ref
    $B/decap-run --plugins $B/plugins $in --side $T/new "$cap" $chain > /dev/null 2>&1 || rc=1
    LOGOS=$T/ref $B/ref-dab "$cap" $args > /dev/null || rc=1
    k=$(ls $T/new | wc -l)
    if [ $k -gt 0 ] && diff -rq $T/new $T/ref > /dev/null; then echo "same  $(basename $cap): $chain: $k logos"
    else echo "DIFF  $(basename $cap): $chain: logos of the stage $k, today $(ls $T/ref | wc -l)"; rc=1; fi
    continue
  fi
  if [ "$ref" = count ]; then           # count <capture> <stage> <n> [<input>]
    set -- $rest; n=$((n + 1)); stage=$1; want=$2; shift 2
    k=$($B/decap-run --plugins $B/plugins "$@" --probe "$cap" 2>/dev/null | grep -c "^ *$stage ")
    if [ "$k" = "$want" ]; then echo "count $(basename $cap): $k of $stage"
    else echo "COUNT $(basename $cap): $k finds of $stage, there should be $want"; rc=1; fi
    continue
  fi
  if [ "$ref" = found ]; then           # found <capture> <stage> <address> [<input>]
    set -- $rest; n=$((n + 1)); stage=$1; at=$2; shift 2; [ "$at" = - ] && at="(single stream)"
    if $B/decap-run --plugins $B/plugins "$@" --probe "$cap" 2>/dev/null | grep -qF -- "$stage $at"; then
      echo "found $(basename $cap): $stage $at"
    else echo "MISSING $(basename $cap): no find of $stage $at"; rc=1; fi
    continue
  fi
  args=${rest%% -- *}; chain=${rest#* -- }; input_of
  $B/decap-run --plugins $B/plugins $in "$cap" $chain > $T/new.ts 2>/dev/null || rc=1
  $B/$ref "$cap" $args > $T/ref.ts || rc=1
  n=$((n + 1))
  if cmp -s $T/new.ts $T/ref.ts && [ -s $T/new.ts ]; then echo "same  $(basename $cap):$in $chain ($(stat -c %s $T/new.ts) bytes)"
  else echo "DIFF  $(basename $cap): $chain: stages $(stat -c %s $T/new.ts), today $(stat -c %s $T/ref.ts)"; rc=1; fi
done < "$2"
rm -rf $T; echo "$n cases, $([ $rc = 0 ] && echo all as expected || echo DIFFERENCES)"; exit $rc
