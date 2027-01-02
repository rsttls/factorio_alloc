#!/usr/bin/env bash
# Electric networks with FA_ALL_OPT=1 against unmodified Factorio, every joule in every tick:
# power switches, brownouts, blackouts, beacons and machines which are built, removed and emptied.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -x "$root/bin/x64/factorio" && -d "$root/data/base" && -f "$lib" ]]
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/electric" "$tmp/mods"
printf '[path]\nread-data=%s/data\nwrite-data=%s\n' "$root" "$tmp" >"$tmp/config.ini"
cat >"$tmp/mods/mod-list.json" <<'EOF_MODS'
{"mods":[{"name":"base","enabled":true},{"name":"elevated-rails","enabled":false},
{"name":"quality","enabled":false},{"name":"recycler","enabled":false},
{"name":"space-age","enabled":false}]}
EOF_MODS
cat >"$tmp/scenarios/electric/control.lua" <<'EOF_LUA'
local W = defines.wire_connector_id
local AMPLE = 1e9
local s

local function put(name, x, y)
  local e = s.create_entity{name=name, position={x, y}, force="player", raise_built=false}
  if not e then error("cannot place " .. name .. " at " .. x .. "," .. y) end
  return e
end

-- Rows of machines and beacons around substations. Grid 1 is left, grid 2 right of the switch.
local function grid(x0, power)
  local g = {machines={}, beacons={}, poles={}}
  for cx = 0, 3 do for cy = 0, 3 do
    local x, y = x0 + cx * 18, cy * 18 - 27
    g.poles[#g.poles+1] = put("substation", x, y)
    for i = 0, 4 do for j = 0, 4 do
      local px, py = x - 7.5 + i * 3, y - 7.5 + j * 3
      if not (i >= 2 and i <= 3 and j >= 2 and j <= 3) then
        local beacon = j == 0
        local list = beacon and g.beacons or g.machines
        list[#list+1] = put(beacon and "beacon" or "assembling-machine-2", px, py)
      end
    end end
  end end
  for _, m in pairs(g.machines) do
    m.set_recipe("iron-gear-wheel")
    m.insert{name="iron-plate", count=4}
  end
  g.source = put("electric-energy-interface", x0 - 12, -30)
  put("substation", x0 - 9, -27).get_wire_connector(W.pole_copper, true).connect_to(
    g.poles[1].get_wire_connector(W.pole_copper, true))
  g.source.electric_buffer_size = power
  g.source.power_production = power
  g.source.energy = power
  return g
end

local function power(g, joules)
  g.source.power_production = joules
  g.source.electric_buffer_size = math.max(joules, 1)
  g.source.energy = joules
end

local A, B, C, switch, switch2
local steps = {
  {"switch closed", function() switch.power_switch_state = true end},
  {"brownout", function() power(A, 4e5) power(B, 3e5) end},
  {"power back", function() power(A, AMPLE) power(B, AMPLE) end},
  {"beacon emptied", function() A.beacons[3].energy = 0 end},
  {"machine emptied", function() B.machines[5].energy = 0 end},
  {"beacon removed", function() table.remove(A.beacons, 2).destroy() end},
  {"beacon built", function() local b = put("beacon", -96, 40) b.surface.create_entity{
    name="substation", position={-93, 40}, force="player"} A.beacons[#A.beacons+1] = b end},
  {"blackout", function() power(A, 0) power(B, 0) end},
  {"switch opened in the dark", function() switch.power_switch_state = false end},
  {"power back on the left", function() power(A, AMPLE) end},
  {"switch closed again", function() switch.power_switch_state = true end},
  {"power back on the right", function() power(B, AMPLE) end},
  {"pole removed", function() A.poles[6].destroy() end},
  {"beacon disabled", function() B.beacons[4].disabled_by_script = true end},
  {"short brownout", function() power(A, 2e5) power(B, 0) end},
  {"ample", function() power(A, AMPLE) end},
  {"switch opened", function() switch.power_switch_state = false end},
  -- Three grids in one network, two of them only have consumers
  {"consumers behind switches", function()
    A.source.destroy() B.source.destroy()
    switch.power_switch_state = true
    switch2.power_switch_state = true end},
  {"brownout behind switches", function() power(C, 5e5) end},
  {"power back behind switches", function() power(C, AMPLE) end},
  {"end", function() end},
}

script.on_init(function()
  s = game.create_surface("electric", {width=400, height=200, default_enable_all_autoplace_controls=false,
    autoplace_settings={entity={treat_missing_as_default=false}, decorative={treat_missing_as_default=false}}})
  s.request_to_generate_chunks({0, 0}, 7)
  s.force_generate_chunk_requests()
  local tiles = {}
  for x = -140, 140 do for y = -60, 60 do tiles[#tiles+1] = {name="lab-dark-1", position={x, y}} end end
  s.set_tiles(tiles)
  for _, e in pairs(s.find_entities()) do e.destroy() end
  A, B = grid(-96, AMPLE), grid(40, AMPLE)
  switch = put("power-switch", 5, -40)
  local l, r = put("big-electric-pole", -14, -40), put("big-electric-pole", 18, -40)
  -- New poles connect to everything in reach, only the switch may join the grids
  l.get_wire_connector(W.pole_copper, true).disconnect_all()
  r.get_wire_connector(W.pole_copper, true).disconnect_all()
  l.get_wire_connector(W.pole_copper, true).connect_to(A.poles[13].get_wire_connector(W.pole_copper, true), false)
  r.get_wire_connector(W.pole_copper, true).connect_to(B.poles[1].get_wire_connector(W.pole_copper, true), false)
  switch.get_wire_connector(W.power_switch_left_copper, true).connect_to(l.get_wire_connector(W.pole_copper, true), false)
  switch.get_wire_connector(W.power_switch_right_copper, true).connect_to(r.get_wire_connector(W.pole_copper, true), false)
  switch.power_switch_state = false
  C = {source=put("electric-energy-interface", 5, 46)}
  power(C, AMPLE)
  switch2 = put("power-switch", -14, 40)
  local c, d = put("substation", 5, 42), put("big-electric-pole", -32, 40)
  c.get_wire_connector(W.pole_copper, true).disconnect_all()
  d.get_wire_connector(W.pole_copper, true).disconnect_all()
  d.get_wire_connector(W.pole_copper, true).connect_to(A.poles[16].get_wire_connector(W.pole_copper, true), false)
  switch2.get_wire_connector(W.power_switch_left_copper, true).connect_to(d.get_wire_connector(W.pole_copper, true), false)
  switch2.get_wire_connector(W.power_switch_right_copper, true).connect_to(c.get_wire_connector(W.pole_copper, true), false)
  switch2.power_switch_state = false
  assert(C.source.electric_network_id ~= A.poles[1].electric_network_id, "the third grid is connected without the switch")
  assert(A.poles[1].electric_network_id ~= B.poles[1].electric_network_id, "the grids are connected without the switch")
end)

local FIRST, STEP = 60, 40
local function sum(list, key)
  local t = 0
  for i, e in pairs(list) do t = t * 0.99 + e[key] * (1 + i % 7) end
  return string.format("%.17g", t)
end
script.on_event(defines.events.on_tick, function(ev)
  local t = ev.tick - FIRST
  if t < -3 then return end
  local step, k = steps[math.floor(math.max(t, 0) / STEP) + 1], t % STEP
  if not step then script.finish_test(true) return end
  log("ELECTRIC " .. step[1] .. " | " .. t .. " | " .. sum(A.beacons, "energy") .. " " .. sum(B.beacons, "energy")
    .. " " .. sum(A.machines, "energy") .. " " .. sum(B.machines, "energy") .. " " .. sum(A.machines, "crafting_progress"))
  if k == 0 and t >= 0 then step[2]() end
end)
EOF_LUA
fail=0
for mode in vanilla ${MODES:-preset steady}; do
    # The smallest limits, so that a small map uses every path
    opts=("LD_PRELOAD=$lib" FA_STATS=2 FA_ALL_OPT=1 FA_EN_LAZY_MIN=4 FA_EN_WINDOW_MIN=256)
    case "$mode" in
        vanilla) opts=() ;;
        preset) ;;
        steady) opts+=(FA_EN_WINDOW=0) ;;
    esac
    log="$tmp/run-$mode.log"
    rc=0
    timeout 180 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario electric --map-gen-seed 1234 --test-ticks 1000 >"$log" 2>&1 || rc=$?
    [[ -n ${KEEP:-} ]] && cp "$log" "$KEEP/electric-$mode.log"
    sed -n 's/^.*ELECTRIC //p' "$log" >"$tmp/events-$mode"
    if (( rc != 0 )) || ! grep -q 'Test passed at tick' "$log"; then
        fail=1
        echo "FAIL electric $mode, rc $rc after $(tail -1 "$tmp/events-$mode" | cut -d'|' -f1,2)"
        grep -aE -m3 -A3 'Error|signal 11|crashed' "$log" | head -8 || true
        [[ $mode == vanilla ]] && exit 1
        continue
    fi
    [[ $mode == vanilla ]] && continue
    if ! grep -qE '\[FA EN LAZY\].* on=1 .*hit=[1-9]' "$log"; then
        echo "FAIL electric $mode, FA_EN_LAZY did not skip anything"; fail=1
    fi
    if ! cmp -s "$tmp/events-vanilla" "$tmp/events-$mode"; then
        fail=1
        echo "FAIL electric $mode, different energy in:"
        { diff "$tmp/events-vanilla" "$tmp/events-$mode" || true; } | sed -n 's/^> \([^|]*\) | \([^|]*\) |.*/  \1 from tick \2/p' | sort -u -k1,1 -t'|' | awk '!s[$1 $2 $3]++' | head -20
    fi
done
(( fail == 0 )) && echo "PASS electric, $(wc -l <"$tmp/events-vanilla") ticks matched unmodified Factorio"
exit $fail
