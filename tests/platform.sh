#!/usr/bin/env bash
# Space platforms with FA_ALL_OPT=1 against unmodified Factorio, in every tick: what the hub reports
# after each way to change its inventories, and the asteroid chunks while collectors come and go.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -x "$root/bin/x64/factorio" && -d "$root/data/space-age" && -f "$lib" ]]
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/platform" "$tmp/mods"
printf '[path]\nread-data=%s/data\nwrite-data=%s\n' "$root" "$tmp" >"$tmp/config.ini"
cat >"$tmp/mods/mod-list.json" <<'EOF_MODS'
{"mods":[{"name":"base","enabled":true},{"name":"elevated-rails","enabled":true},
{"name":"quality","enabled":true},{"name":"recycler","enabled":true},
{"name":"space-age","enabled":true}]}
EOF_MODS
cat >"$tmp/scenarios/platform/control.lua" <<'EOF_LUA'
local I = defines.inventory
local W = defines.wire_connector_id
local P, P2, bays, collectors = nil, nil, {}, {}
local function main(p) return (p or P).hub.get_inventory(I.hub_main) end
local function trash(p) return (p or P).hub.get_inventory(I.hub_trash) end
local function put(p, name, x, y, extra)
  local d = {name=name, position={x, y}, force="player", raise_built=false}
  for k, v in pairs(extra or {}) do d[k] = v end
  return p.surface.create_entity(d)
end
local function kill(p)
  for i = 0, 11 do
    local a = put(p, i % 2 == 0 and "medium-metallic-asteroid" or "small-carbonic-asteroid", -33 + i * 6, -40 + i % 3, {force="enemy"})
    if a then a.die() end
  end
end
local function platform(name)
  local p = game.forces.player.create_space_platform{name=name, planet="nauvis", starter_pack="space-platform-starter-pack"}
  p.apply_starter_pack()
  local t = {}
  for x = -40, 40 do for y = -25, 30 do t[#t+1] = {name="space-platform-foundation", position={x, y}} end end
  p.surface.set_tiles(t)
  local cc = put(p, "constant-combinator", 6, 6)
  for _, c in pairs{W.circuit_red, W.circuit_green} do
    assert(cc.get_wire_connector(c, true).connect_to(p.hub.get_wire_connector(c, true)), "no wire")
  end
  p.hub.get_or_create_control_behavior().read_contents = true
  p.schedule = {current=1, records={{station="nauvis", wait_conditions={
    {type="item_count", compare_type="and", condition={first_signal={type="item", name="iron-plate"}, comparator=">", constant=100000000}},
    {type="item_count", compare_type="or", condition={first_signal={type="item", name="coal", quality="rare"}, comparator=">", constant=100000000}}}}}}
  p.paused = false
  return p
end
local steps = {
  {"insert", function() main().insert{name="iron-plate", count=5000} main().insert{name="copper-plate", count=777, quality="rare"} end},
  {"remove", function() main().remove{name="iron-plate", count=1234} end},
  {"remove all of one item", function() main().remove{name="copper-plate", count=777, quality="rare"} end},
  {"set_stack", function() main()[20].set_stack{name="steel-plate", count=50} main()[1].set_stack{name="coal", count=7} end},
  {"stack count", function() main()[20].count = 13 end},
  {"stack clear", function() main()[20].clear() end},
  {"swap between main and trash", function() trash()[1].set_stack{name="stone", count=33} main()[3].swap_stack(trash()[1]) end},
  {"transfer", function() trash()[2].set_stack{name="wood", count=33} main()[30].transfer_stack(trash()[2]) end},
  {"trash only", function() trash().insert{name="iron-ore", count=99} end},
  {"ammo and durability", function() main().insert{name="firearm-magazine", count=20} main().insert{name="repair-pack", count=5} end},
  {"drain", function() local m = main() for i = 1, #m do local s = m[i] if s.valid_for_read then
     if s.name == "firearm-magazine" then s.drain_ammo(25) elseif s.name == "repair-pack" then s.drain_durability(350) end end end end},
  {"sort", function() main().sort_and_merge() end},
  {"food", function() main().insert{name="yumako", count=100} main().insert{name="bioflux", count=40, quality="epic"} main().insert{name="raw-fish", count=10} end},
  {"spoil one", function() local m = main() for i = 1, #m do local s = m[i] if s.valid_for_read and s.name == "yumako" then s.spoil() break end end end},
  {"spoil soon", function() local m = main() for i = 1, #m do local s = m[i] if s.valid_for_read and s.spoil_tick > 0 then s.spoil_tick = game.tick + 5 + i end end end},
  {"item with data", function() main()[40].set_stack{name="power-armor-mk2"} main()[41].set_stack{name="blueprint"} end},
  {"cargo bays", function() for i = 0, 3 do bays[#bays+1] = put(P, "cargo-bay", 6 + 4 * i, 0) end end},
  {"fill up", function() main().insert{name="stone-brick", count=1000000} end},
  {"bay removed", function() table.remove(bays).destroy() end},
  {"bay died", function() table.remove(bays).die() end},
  {"requests", function() local s = P.hub.get_logistic_point(defines.logistic_member_index.space_platform_hub_requester).add_section()
     s.set_slot(1, {value={type="item", name="iron-plate", quality="normal"}, min=10, max=20}) end},
  {"inserters", function() put(P, "steel-chest", 8, 8) local e = put(P, "stack-inserter", 5, 5) end},
  {"marked", function() assert(not P.hub.order_deconstruction("player"), "hubs cannot be marked") main().insert{name="coal", count=10} end},
  {"clear", function() main().clear() end},
  {"refill", function() for _, q in pairs{"normal","uncommon","rare","epic","legendary"} do for _, n in pairs{"pipe","gear","iron-gear-wheel","plastic-bar"} do
     if prototypes.item[n] then main().insert{name=n, count=150, quality=q} end end end end},
  {"second platform", function() P2 = platform("two") main(P2).insert{name="ice", count=500} end},
  {"copy", function() for i = 1, 20 do main(P2)[i + 20].set_stack(main()[i]) end end},
  {"force merged", function() game.create_force("other") game.merge_forces("other", "player") end},
  -- From here there is one platform: two in turns would hide a stale copy of the collectors
  {"platform gone", function() P2.destroy(1) end},
  {"collectors", function() for i = 0, 5 do collectors[#collectors+1] = put(P, "asteroid-collector", -30 + i * 10, -26, {direction=defines.direction.north}) end assert(#collectors == 6, "collectors missing") end},
  {"collector rotated", function() for _, c in pairs(collectors) do c.rotate() end end},
  {"collector quality", function() local c = collectors[1] local n = put(P, "asteroid-collector", c.position.x, c.position.y, {direction=c.direction, fast_replace=true, quality="legendary"}) collectors[1] = n or c end},
  {"collector removed", function() table.remove(collectors, 3).destroy() end},
  -- Not the oldest one, and the number stays the same
  {"collector swapped", function() local c = table.remove(collectors, 3) local x, y = c.position.x, c.position.y c.destroy() collectors[#collectors+1] = put(P, "asteroid-collector", x + 2, y, {direction=0}) end},
  {"collector disabled", function() collectors[1].disabled_by_script = true end},
  {"third platform", function() P2 = platform("three") for i = 0, 3 do put(P2, "asteroid-collector", -24 + i * 9, -26, {direction=0}) end end},
  {"end", function() end},
}
script.on_init(function() local f = game.forces.player f.research_all_technologies() f.unlock_space_platforms() P = platform("one") end)
local function sig(p)
  if not (p and p.valid and p.hub) then return "-" end
  local t = {}
  for _, s in pairs(p.hub.get_signals(W.circuit_red) or {}) do t[#t+1] = s.signal.name .. "/" .. (s.signal.quality and (s.signal.quality.name or s.signal.quality) or "n") .. "=" .. s.count end
  table.sort(t) return table.concat(t, " ")
end
local function chunks(p)
  if not (p and p.valid and p.surface) then return "-" end
  local n, h = 0, 0
  for _, c in pairs(p.find_asteroid_chunks_filtered{}) do n = n + 1 h = (h * 0.9 + c.position.x * 3 + c.position.y) end
  return n .. ":" .. string.format("%.12g", h)
end
script.on_event(defines.events.on_tick, function(ev)
  local t = ev.tick - 30
  if t < 0 then return end
  local step, k = steps[math.floor(t / 60) + 1], t % 60
  if not step then script.finish_test(true) return end
  if k == 0 then step[2]() end
  if k % 10 == 3 then kill(P) if P2 and P2.valid then kill(P2) end end
  log("PLATFORM " .. step[1] .. " | " .. t .. " | " .. sig(P) .. " | " .. sig(P2) .. " | " .. chunks(P) .. " | " .. chunks(P2))
end)
EOF_LUA
fail=0
for mode in vanilla ${MODES:-preset shadow}; do
    opts=("LD_PRELOAD=$lib" FA_STATS=2 FA_ALL_OPT=1)
    case "$mode" in
        vanilla) opts=() ;;
        preset) ;;
        shadow) opts+=(FA_HUB_COUNTS=2 FA_AC_SPAWN=2) ;;
    esac
    log="$tmp/run-$mode.log"
    rc=0
    timeout 180 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario platform --map-gen-seed 1234 --test-ticks 3000 >"$log" 2>&1 || rc=$?
    [[ -n ${KEEP:-} ]] && cp "$log" "$KEEP/platform-$mode.log"
    sed -n 's/^.*PLATFORM //p' "$log" >"$tmp/events-$mode"
    if (( rc != 0 )) || ! grep -q 'Test passed at tick' "$log"; then
        fail=1
        echo "FAIL platform $mode, rc $rc after $(tail -1 "$tmp/events-$mode" | cut -d'|' -f1,2)"
        grep -aE -m3 -A6 'Error|signal 11|crashed' "$log" | head -12 || true
        [[ $mode == vanilla ]] && exit 1
        continue
    fi
    if [[ $mode == vanilla ]]; then
        # A scenario that does nothing would compare equal as well
        for want in 'stone-brick/n=' 'spoilage/epic=40' 'coal/n=17' 'plastic-bar/legendary=150'; do
            grep -q "$want" "$tmp/events-vanilla" || { echo "FAIL platform, the hub never reported $want"; exit 1; }
        done
        continue
    fi
    grep -qE '\[FA HUB_COUNTS\].* on=1 hubs=[1-9].* mism=0$' "$log" || { echo "FAIL platform $mode, FA_HUB_COUNTS: $(grep -a 'FA HUB_COUNTS. mode' "$log")"; fail=1; }
    grep -qE '\[FA AC_SPAWN\].* on=1 .*offers=[1-9].* mism=0$' "$log" || { echo "FAIL platform $mode, FA_AC_SPAWN: $(grep -a 'FA AC_SPAWN. mode' "$log")"; fail=1; }
    if ! cmp -s "$tmp/events-vanilla" "$tmp/events-$mode"; then
        fail=1
        echo "FAIL platform $mode, different from tick:"
        { diff "$tmp/events-vanilla" "$tmp/events-$mode" || true; } | sed -n 's/^> \([^|]*\) | \([^|]*\) |.*/  \1, \2/p' | sort -u -t, -k1,1 | head -20
    fi
done
(( fail == 0 )) && echo "PASS platform, $(wc -l <"$tmp/events-vanilla") ticks matched unmodified Factorio"
exit $fail
