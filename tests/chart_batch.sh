#!/usr/bin/env bash
# Factorio does not process a force's chart queue without a player.
# --test-scenario supplies a player, unlike --scenario2map on its own.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -x "$root/bin/x64/factorio" && -d "$root/data/base" && -f "$lib" ]]
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/refresh" "$tmp/mods"
cat >"$tmp/config.ini" <<EOF_CONFIG
[path]
read-data=$root/data
write-data=$tmp
EOF_CONFIG
cat >"$tmp/mods/mod-list.json" <<'EOF_MODS'
{"mods":[{"name":"base","enabled":true},{"name":"elevated-rails","enabled":false},
{"name":"quality","enabled":false},{"name":"recycler","enabled":false},
{"name":"space-age","enabled":false}]}
EOF_MODS
cat >"$tmp/scenarios/refresh/control.lua" <<'EOF_LUA'
local function record(kind,tick,f,p)
  log("CBTRACE "..kind.." "..tick.." "..f.index.." "..p.x.." "..p.y)
end
script.on_init(function()
  assert(not script.active_mods["space-age"] and not script.active_mods.quality)
  local s, f = game.surfaces[1], game.forces.player
  s.request_to_generate_chunks({0,0},11)
  s.force_generate_chunk_requests()
  local function put(name,x,y)
    return assert(s.create_entity{name=name,position={x,y},force=f})
  end
  for i=-1,1 do for j=-1,1 do
    local x,y=i*224,j*224
    put("substation",x,y)
    local power=put("electric-energy-interface",x+3,y)
    power.power_production=1e8
    power.electric_buffer_size=1e9
    put("radar",x-3,y)
  end end
  local other=game.create_force("observer")
  f.set_friend(other,true)
  other.set_friend(f,true)
  f.chart(s,{{-320,-320},{320,320}})
end)
script.on_event(defines.events.on_chunk_charted,function(e)
  record("charted",e.tick,e.force,e.position)
end)
script.on_event(defines.events.on_sector_scanned,function(e)
  record("scan",e.tick,e.radar.force,e.chunk_position)
end)
script.on_event(defines.events.on_tick,function(e)
  local s,f=game.surfaces[1],game.forces.player
  if e.tick == 120 then f.unchart_chunk({-1,2},s) end
  if e.tick == 150 then f.share_chart=true end
  if e.tick == 200 then f.share_chart=false end
  if e.tick == 215 then f.clear_chart(s) end
  if e.tick == 225 then f.chart(s,{{-256,-256},{255,255}}) end
  if e.tick % 10 == 0 then
    for _,force in ipairs({f,game.forces.observer}) do
      local row={}
      for x=-10,10 do for y=-10,10 do
        row[#row+1]=force.is_chunk_charted(s,{x,y}) and "1" or "0"
      end end
      log("CBTRACE grid "..e.tick.." "..force.index.." "..table.concat(row))
    end
  end
  if e.tick == 365 then script.finish_test(true) end
end)
EOF_LUA
for mode in 0 2 3 4 5 1 preset relaxed override allocator; do
    opts=("LD_PRELOAD=$lib" FA_STATS=1)
    case "$mode" in
        0) opts=() ;;
        preset) opts+=(FA_ALL_OPT=1) ;;
        relaxed) opts+=(FA_ALL_OPT=1 FA_RELAXED=1) ;;
        override) opts+=(FA_ALL_OPT=1 FA_CB_SKIP=0 FA_CHART_BATCH=0) ;;
        allocator) ;;
        *) opts=("LD_PRELOAD=$lib" FA_STATS=2 FA_SYM=0 "FA_CHART_BATCH=$mode") ;;
    esac
    log="$tmp/run-$mode.log"
    if ! timeout 90 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario refresh --map-gen-seed 1234 --test-ticks 380 >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        sed -n '/Error/,+7p' "$log" | tail -10 >&2
        exit 1
    fi
    sed -n 's/^.*CBTRACE /CBTRACE /p' "$log" >"$tmp/events$mode"
    grep -q 'CBTRACE charted' "$tmp/events$mode"
    cmp "$tmp/events0" "$tmp/events$mode"
    case "$mode" in
        0) continue ;;
        preset|relaxed)
            skip=3
            if [[ $mode == relaxed ]]; then skip=1; fi
            grep -Fq "cbsk=$skip(on=1)" "$log"
            grep -Fq 'chart=1(on=1)' "$log"
            grep -Fq 'pollpf=0(on=0)' "$log"
            continue ;;
        override|allocator)
            grep -Fq 'cbsk=0(on=0)' "$log"
            grep -Fq 'chart=0(on=0)' "$log"
            continue ;;
    esac
    line=$(grep -F '[FA CHART_BATCH]' "$log")
    echo "$line"
    [[ $line == *"mode=$mode on=1 "* && $line == *'mism=0 pending=0' ]]
    if (( mode == 5 )); then
        [[ $line =~ requests=([1-9][0-9]*) ]]
        [[ $line == *"appended=0 dup=0 native=${BASH_REMATCH[1]} drained=0 batches=0 "* ]]
        [[ $line =~ pipelined=[1-9] ]]
        continue
    fi
    if (( mode != 4 )); then
        [[ $line =~ appended=[1-9] && $line =~ dup=[1-9] && $line =~ native=[1-9] ]]
    fi
    if (( mode != 3 )); then [[ $line =~ drained=[1-9] ]]; fi
    if (( mode == 2 )); then
        [[ $line =~ drained=([0-9]+) ]]
        pops=${BASH_REMATCH[1]}
        [[ $line == *"drain_checks=$pops "* ]]
        [[ $line =~ submit_checks=[1-9] && $line =~ drain_checks=[1-9] ]]
    elif (( mode == 1 || mode == 4 )); then
        [[ $line == *"drained=$pops "* ]]
    fi
done
echo "PASS chart_batch, $(wc -l <"$tmp/events0") events and chart snapshots matched unmodified Factorio"
