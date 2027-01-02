#!/usr/bin/env bash
# A script which fails in an event raised by the update of an entity ends the scenario
# with its message. The error has to pass the functions which our hooks replace, or the
# whole game crashes instead.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -x "$root/bin/x64/factorio" && -d "$root/data/base" && -f "$lib" ]]
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/mods"
echo '{"mods":[{"name":"base","enabled":true},{"name":"elevated-rails","enabled":false},{"name":"quality","enabled":false},{"name":"recycler","enabled":false},{"name":"space-age","enabled":false}]}' >"$tmp/mods/mod-list.json"

game() {
    env "${vars[@]}" timeout 60 "$root/bin/x64/factorio" -c "$dir/config.ini" --mod-directory "$tmp/mods" "$@" >"$dir/log" 2>&1
}

# scenario NAME EVENT LUA: LUA prepares surface s with force f, EVENT has to happen within 3000 ticks
scenario() {
    dir=$tmp/$1
    mkdir -p "$dir/scenarios/boom"
    printf '[path]\nread-data=%s\nwrite-data=%s\n' "$root/data" "$dir" >"$dir/config.ini"
    cat >"$dir/scenarios/boom/control.lua" <<EOF_LUA
script.on_init(function()
  local s, f = game.surfaces[1], game.forces.player
  s.request_to_generate_chunks({0, 0}, 1)
  s.force_generate_chunk_requests()
  for _, e in pairs(s.find_entities({{-24, -24}, {24, 24}})) do e.destroy() end
  s.create_entity{name="electric-energy-interface", position={5, 5}, force=f}
  s.create_entity{name="substation", position={0, 5}, force=f}
  $3
end)
script.on_event(defines.events.$2, function() if game.tick > 0 then error("script_error_test") end end)
EOF_LUA
    vars=(A=1)
    game --scenario2map boom || { tail "$dir/log"; echo "FAIL $1: no map"; return 1; }
    local flags
    for flags in "A=1" "LD_PRELOAD=$lib FA_ALL_OPT=1" "LD_PRELOAD=$lib FA_ALL_OPT=1 FA_RELAXED=1"; do
        read -ra vars <<<"$flags"
        game --benchmark boom.zip --benchmark-ticks 3000 || true
        if ! grep -q script_error_test "$dir/log"; then echo "FAIL $1: $2 did not happen with $flags"; return 1; fi
        if grep -q 'Unhandled exception\|Received ' "$dir/log" || ! grep -q Goodbye "$dir/log"; then
            grep 'Unhandled\|Received ' "$dir/log" || true
            echo "FAIL $1: the game crashed with $flags"
            return 1
        fi
    done
    echo "PASS $1"
}

status=0
pids=()
scenario projectile on_entity_died '
  local c = s.create_entity{name="wooden-chest", position={10.5, 0.5}, force="enemy"}
  s.create_entity{name="rocket", position={-10, 0}, target=c, speed=0.5, force=f}' & pids+=($!)
scenario radar on_sector_scanned 's.create_entity{name="radar", position={-3, 0}, force=f}' & pids+=($!)
for p in "${pids[@]}"; do wait "$p" || status=1; done
scenario lab on_research_finished '
  local lab = s.create_entity{name="lab", position={-3, 0}, force=f}
  lab.insert{name="automation-science-pack", count=50}
  f.laboratory_speed_modifier = 10
  f.research_all_technologies()
  f.technologies["automation"].researched = false
  assert(f.add_research("automation"))' & pids=($!)
for p in "${pids[@]}"; do wait "$p" || status=1; done
exit $status
