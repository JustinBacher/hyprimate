#!/usr/bin/env bash
# Exercise the production shader path in a disposable nested compositor.
check_workspace_presentations() {
    local log=$1 monitor=$2 owners=$3
    awk -v monitor="$monitor" -v owners="$owners" '
        function fail(message) { reason=message; exit 1 }
        function field(key, i, value, prefix) {
            prefix=key "="
            for (i=1; i<=NF; i++) if (index($i, prefix)==1) {
                if (value!="") fail("duplicate " key)
                value=substr($i, length(prefix)+1)
                if (value=="") fail("empty " key)
            }
            return value
        }
        BEGIN { if (split(owners, expected) != 18) fail("invalid study plan") }
        /\[hyprimate\] workspace request / && field("accepted")=="true" {
            if (pending) fail("next request arrived without a presentation")
            if (rotation_landing) fail("Rotation did not reach its endpoint")
            if (field("monitor")!=monitor) fail("unexpected request monitor")
            # Force string comparison: composition IDs are opaque, not numbers.
            src="id:" field("before"); dst="id:" field("after")
            if (src=="id:" || dst=="id:" || src==dst) fail("invalid request identities")
            pending=1
        }
        /\[hyprimate\] workspace presented / {
            if (!pending || count>=18) fail("unmatched presentation")
            if (field("monitor")!=monitor || "id:" field("source")!=src ||
                "id:" field("destination")!=dst) fail("presentation does not match request")
            owner=field("style")
            if (owner!=expected[count+1]) fail("expected " expected[count+1] ", got " owner)
            pending=0; count++
            if (count<=2) rotation_landing=1
        }
        /\[hyprimate\] workspace landed / && field("monitor")==monitor {
            rotation_landing=0
        }
        END {
            if (reason || pending || rotation_landing || count!=18) {
                print "expected 18 request-matched workspace presentations; found " count+0 \
                    (reason ? ": " reason : "") > "/dev/stderr"
                exit 1
            }
        }
    ' "$log"
}

check_smoke_draws() {
    jq -e '
        (.dropped_style_samples // 0) == 0 and (.dropped_monitor_samples // 0) == 0 and
        ([.styles[] | select(.domain == "window" and .drawn_frames > 0) | .style] |
         length > 0 and all(. == "shader"))
    ' >/dev/null
}

# Allow CPU-only receipt checks to source these functions without starting the runner.
[[ ${BASH_SOURCE[0]} == "$0" ]] || return 0
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
for tool in hyprctl jq kitty; do
    command -v "$tool" >/dev/null || { echo "missing required tool: $tool" >&2; exit 1; }
done
log=$(mktemp)
nested_log=${HYPRIMATE_NESTED_LOG:-$(mktemp)}
runner=''
cleanup() {
    [[ -z $runner ]] || { kill "$runner" 2>/dev/null || true; wait "$runner" 2>/dev/null || true; }
    rm -f "$log"
    [[ -n ${HYPRIMATE_NESTED_LOG:-} ]] || rm -f "$nested_log"
}
trap cleanup EXIT
IFS=$' \t\n' read -r -d '' -a styles <<<"${CHECK_STYLES-liquid paper cloth swarm bubble smoke burn}" || true
(( ${#styles[@]} > 0 )) || { echo "CHECK_STYLES selects no styles" >&2; exit 1; }
workspace_checked=0
for style in "${styles[@]}"; do
    : >"$log"
    HYPRIMATE_NESTED_LOG="$nested_log" "$root/tests/nested/run.sh" --style "$style" --no-build --no-window >"$log" 2>&1 &
    runner=$!
    instance=''
    for _ in $(seq 100); do
        kill -0 "$runner" 2>/dev/null || { cat "$log" >&2; exit 1; }
        instance=$(awk '/^  instance=/ {sub(/^  instance=/, ""); print; exit}' "$log")
        [[ -n $instance ]] && break
        sleep .1
    done
    [[ -n $instance ]] || { echo "$style: nested compositor did not become ready" >&2; cat "$log" >&2; exit 1; }
    compositor_log=${XDG_RUNTIME_DIR:-/tmp}/hypr/$instance/hyprland.log
    [[ -f $nested_log && -r $nested_log && -f $compositor_log && -r $compositor_log ]] || {
        echo "$style: nested compositor logs are missing or unreadable" >&2; exit 1;
    }
    hc() { hyprctl -i "$instance" "$@"; }
    output_ready() { hc monitors -j | jq -e 'any(.[]; .width > 0 and .height > 0 and .name != "FALLBACK")' >/dev/null; }
    for _ in {1..20}; do output_ready && break; sleep .1; done
    if ! output_ready; then
        # A nested backend can start IPC before announcing its first Wayland output.
        # Ask this disposable instance for an output; do not map a client to a 0x0 fallback.
        result=$(hc output create wayland hyprimate-test)
        [[ $result == ok ]] || { echo "$style: could not create nested output: $result" >&2; exit 1; }
        for _ in {1..50}; do output_ready && break; sleep .1; done
        output_ready || { echo "$style: no usable nested Wayland output" >&2; exit 1; }
    fi
    smoke_profile_start() {
        local result
        result=$(hc hyprimate:profile start)
        [[ $result == ok ]] || { echo "smoke: could not start profile: $result" >&2; exit 1; }
    }
    smoke_profile_stop() {
        hc hyprimate:profile stop | check_smoke_draws || {
            echo "smoke: $1 did not draw exclusively through shader" >&2; exit 1;
        }
    }
    if [[ $style == smoke ]]; then smoke_profile_start; fi
    hc dispatch 'hl.dsp.exec_cmd("kitty")' >/dev/null
    address=''
    for _ in $(seq 100); do
        kill -0 "$runner" 2>/dev/null || { cat "$log" >&2; exit 1; }
        address=$(hc clients -j | jq -r 'first(.[] | select(.class == "kitty" and .mapped) | .address) // empty')
        [[ -n $address ]] && break
        sleep .1
    done
    if [[ -z $address ]]; then
        echo "$style: kitty did not map within 10 seconds (instance $instance)" >&2
        hc clients -j >&2 || true
        cat "$log" >&2
        tail -n 80 "$nested_log" >&2 || true
        exit 1
    fi
    result=$(hc dispatch "hl.dsp.focus({ window = \"address:$address\" })")
    [[ $result == ok ]] || { echo "$style: could not focus kitty: $result" >&2; exit 1; }
    sleep 2
    if [[ $style == smoke ]]; then smoke_profile_stop open; fi
    hc dispatch 'hl.dsp.window.float({ action = "toggle" })' >/dev/null
    if [[ $style == smoke ]]; then
        # Do not credit the float transition as the explicit Move's draw.
        sleep 2
        smoke_profile_start
    fi
    before_pos=$(hc clients -j | jq -r --arg a "$address" '.[] | select(.address == $a) | .at | @tsv')
    hc dispatch 'hl.dsp.window.move({ x = 120, y = 80, relative = true })' >/dev/null
    sleep 2
    after_pos=$(hc clients -j | jq -r --arg a "$address" '.[] | select(.address == $a) | .at | @tsv')
    [[ -n $before_pos && -n $after_pos && $before_pos != "$after_pos" ]] || { echo "$style: window did not move" >&2; exit 1; }
    if [[ $style == smoke ]]; then smoke_profile_stop move; fi
    if (( ! workspace_checked )); then
        workspace_monitor=$(hc activeworkspace -j | jq -er '.monitor | select(type == "string" and length > 0)')
        workspace_owners=()
        # Keep the logical study styles while requiring the actual renderer owners.
        for study in rotation planet_hop cube:solid cube:inside_out lava:cooling_flow lava:basalt_flow lava:pahoehoe lava:crust_plates lava:burn_up; do
            workspace_style=${study%%:*}
            options=''
            if [[ $study == cube:* ]]; then
                options=", options = { cube = { variant = \"${study#*:}\" } }"
            elif [[ $study == lava:* ]]; then
                lava_variant=${study#lava:}
                window_behavior=melt_with_workspace
                if [[ $lava_variant == burn_up ]]; then
                    lava_variant=crust_plates
                    window_behavior=burn_up
                fi
                options=", options = { lava = { variant = \"$lava_variant\", window_behavior = \"$window_behavior\" } }"
            fi
            result=$(hc eval "hl.config({ plugin = { hyprimate = { workspace = { enabled = true, style = \"$workspace_style\" $options } } } })")
            [[ $result == ok ]] || { echo "$study settings rejected: $result" >&2; exit 1; }
            workspace_owner=shader
            if [[ $workspace_style == lava ]]; then workspace_owner=lava; fi
            target=2
            # Rotation must finish even when Hyprland retires its empty source.
            if [[ $study == rotation ]]; then target=10; fi
            for workspace in "$target" 1; do
                workspace_owners+=("$workspace_owner")
                result=$(hc dispatch "hl.dsp.focus({ workspace = $workspace })")
                [[ $result == ok ]] || { echo "workspace $workspace switch failed: $result" >&2; exit 1; }
                sleep 1
                [[ $(hc activeworkspace -j | jq -r '.id') == "$workspace" ]] || {
                    echo "nested compositor did not switch to workspace $workspace" >&2; exit 1;
                }
                if [[ $study == rotation && $workspace == 10 ]]; then
                    hc activeworkspace -j | jq -e '.windows == 0 and (.ispersistent | not)' >/dev/null || {
                        echo "Rotation test requires an empty, non-persistent workspace 10" >&2; exit 1;
                    }
                elif [[ $study == rotation ]]; then
                    hc workspaces -j | jq -e 'all(.[]; .id != 10)' >/dev/null || {
                        echo "empty workspace 10 was not retired after the return switch" >&2; exit 1;
                    }
                fi
            done
        done
        result=$(hc dispatch "hl.dsp.focus({ window = \"address:$address\" })")
        [[ $result == ok ]] || { echo "could not refocus nested kitty: $result" >&2; exit 1; }
    fi
    if [[ $style == smoke ]]; then smoke_profile_start; fi
    hc dispatch 'hl.dsp.window.close()' >/dev/null
    sleep 2
    kill -0 "$runner" 2>/dev/null || { cat "$log" >&2; exit 1; }
    [[ $(hc clients -j | jq --arg a "$address" '[.[] | select(.address == $a)] | length') == 0 ]] || { echo "$style: window did not close" >&2; exit 1; }
    if [[ $style == smoke ]]; then smoke_profile_stop close; fi
    # Exercise teardown while the driver, work-buffer pool and output are still live.
    # A process exit alone cannot distinguish safe cleanup from context destruction.
    plugin=${HYPRIMATE_PLUGIN:-$root/build/hyprimate.so}
    result=$(hc plugin unload "$plugin")
    [[ $result == ok ]] || { echo "$style: plugin unload failed: $result" >&2; exit 1; }
    hc monitors -j | jq -e 'any(.[]; .width > 0 and .height > 0)' >/dev/null
    result=$(hc plugin load "$plugin")
    [[ $result == ok ]] || { echo "$style: plugin reload failed: $result" >&2; exit 1; }
    echo "$style: unloaded and reloaded with a live output"
    # The compositor buffers its file log. Stop it before inspecting presentation
    # evidence or GL errors, so a quiet final frame cannot go unobserved.
    kill "$runner"
    wait "$runner" || true
    runner=''
    [[ -f $nested_log && -r $nested_log && -f $compositor_log && -r $compositor_log ]] || {
        echo "$style: nested compositor logs are missing or unreadable" >&2; exit 1;
    }
    grep_status=0
    grep -Ei 'GL_INVALID_|OpenGL error|GL error|failed to (compile|link).*shader' "$nested_log" "$compositor_log" || grep_status=$?
    if (( grep_status == 0 )); then
        echo "$style: GL error in nested compositor log" >&2
        exit 1
    elif (( grep_status != 1 )); then
        echo "$style: failed to read nested compositor logs" >&2
        exit 1
    fi
    if [[ $style == smoke ]]; then
        grep_status=0
        grep -E 'using native fallback|falling back to the native renderer|shader (open|move|close) instance fault:' \
            "$nested_log" "$compositor_log" || grep_status=$?
        if (( grep_status != 1 )); then
            echo "smoke: shader fallback/fault found or nested logs unreadable" >&2
            exit 1
        fi
    fi
    if (( ! workspace_checked )); then
        check_workspace_presentations "$compositor_log" "$workspace_monitor" "${workspace_owners[*]}"
        echo "Rotation presented 1 -> 10 -> 1; Planet Hop, Cube and Lava variants presented 1 -> 2 -> 1"
        workspace_checked=1
    fi
    echo "$style: open, move and close passed"
done
