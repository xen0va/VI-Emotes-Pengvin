-- VI Emotes for VISE (GTA VI 1.0.2.1)
--
-- A port of the RDR2 "Emote Wheel" mod: a Fortnite-style wheel of 8 emotes per page, the
-- RDR2 mod's own 115 emotes (their real body animations, played by the vi-emotes-pose.asi
-- plugin), their intro + loop music, walking emotes, and NPC sync: the people around you
-- dance your emote with you, in time, and keep dancing when you walk away.
--
--   B (hold)            open the wheel, release B to play the highlighted emote
--   B (tap)             stop the emote, or play the last one again
--   In the wheel        1-8 pick a slot, 0 clears it (release = nothing happens),
--                       MOUSE WHEEL, COMMA / PERIOD or PAGE UP / PAGE DOWN change page,
--                       the mouse (with vise-mnk mouse look) or the right stick aims
--   Controller          hold D-pad LEFT to open the wheel, right stick aims,
--                       LB / RB (L1 / R1) change page, B (Circle) cancels, Y (Triangle) toggles NPC sync,
--                       release D-pad LEFT to play; tap D-pad LEFT stops / repeats last emote
--   Y                   NPC sync: people nearby dance your emote with you; Y again stops them
--   W during a walking emote (marked "W" in the wheel) walks while you dance;
--   any other move (A, S, D, SPACE) ends the emote.
--
-- Keys avoid VODKA's own keyboard bindings and vise-mnk (I/J/K/L turn the camera there).
-- VISE menu: Insert > Extensions & Custom Menus > VI Emotes.
-- Emotes: scripts/lib/vi_emotes_rdr.luau (made by rdr_to_vian.py). Media: scripts/vi_emotes/rdr/.
-- Body animations: scripts/vi_emotes/poses/*.vian + plugins/vi-emotes-pose.asi. Without the
-- plugin (or if it cannot pose a ped) each emote falls back to a GTA dance.

local RDR = require("vi_emotes_rdr")
local has_list, OLD_LIST = pcall(require, "vi_emotes_list")
local has_fn, FN_LIST = pcall(require, "vi_emotes_fortnite")

local has_bridge, MenuBridge = pcall(require, "menu_bridge")
if not has_bridge then
    MenuBridge = nil
end

local TAG = "[VI Emotes] "
local SLOTS = 8
local HOLD_OPEN_S = 0.18
local UI_DIR = "vi_emotes/ui/"
local RDR_DIR = "vi_emotes/rdr/"
local FN_DIR = "vi_emotes/fortnite/"
local MUSIC_DIR = "vi_emotes/music/"
local SETTINGS_VERSION = 10
local MUSIC_GAIN = 0.55       -- overall music level (the menu volume multiplies this)
local WALK_SPEED = 1.4        -- metres a second of GTA's walk (move rate 1)
local DEFAULT_DANCE = 0xAF92DD46 -- stand_dance_techno_high: stand-in when there is no body animation
local RESCAN_INTERVAL = 1.0   -- seconds between full-area NPC rescans while sync is active

-- ---------------------------------------------------------------------------
-- Settings (saved in scripts/.data/vi_emotes.json)
-- ---------------------------------------------------------------------------

local DEFAULTS = {
    version = SETTINGS_VERSION,
    wheel_key = "T",         -- PengVIn: B is the phone on its keyboard layout
    sync_key = "Y",
    pad_button = "DPAD_LEFT",
    pad_page_mode = "BUMPERS", -- "BUMPERS" (L1/R1, default) or "TRIGGERS" (L2/R2)
    use_pose = true,         -- the RDR2 body animations (vi-emotes-pose plugin)
    party_auto = false,      -- people nearby join in by themselves when you dance
    sync_radius = 500,       -- metres (full streaming radius)
    sync_max = 500,          -- people at most (full rendered crowd)
    cancel_on_move = true,
    music = true,            -- play the emote's music
    music_volume = 1.0,      -- 0.25 .. 2
    ui_sounds = true,        -- wheel tick / open / play sounds
    slow_wheel = false,      -- slow motion while the wheel is open (off by default)
    show_hud = false,        -- bottom status banner showing active emote and dancing NPC count
    wheel_in_vehicle = false,-- allow opening the emote wheel inside vehicles (off by default to keep car radio clean)
    quick_tap = false,       -- tap the wheel button to stop or replay the last emote (off by default: hold-only wheel)
    extra_pages = false,     -- also the GTA dances and the Fortnite-track pages of the first versions
}

local settings = {}
for k, v in pairs(DEFAULTS) do
    settings[k] = v
end

local function load_settings()
    local ok, saved = pcall(vise.storage.get, "settings")
    if ok and type(saved) == "table" then
        local version = tonumber(saved.version) or 1
        for k, v in pairs(saved) do
            if DEFAULTS[k] ~= nil and type(v) == type(DEFAULTS[k]) and k ~= "version" then
                settings[k] = v
            end
        end
        if version < 2 then
            -- version 1 used J / P, which VODKA and vise-mnk already use
            settings.wheel_key = DEFAULTS.wheel_key
        end
        if version < 3 then
            -- version 3 is the RDR2 port: sync key and NPC sync numbers of the RDR2 mod
            if type(saved.party_key) == "string" and saved.party_key ~= "P" and saved.party_key ~= "J" then
                settings.sync_key = saved.party_key
            end
        end
        if version < 5 then
            -- version 5 raises NPC sync radius and crowd limit to full CPed pool
            settings.sync_radius = DEFAULTS.sync_radius
            settings.sync_max = DEFAULTS.sync_max
        end
        if version < 6 then
            -- version 6 disables wheel slow-motion by default
            settings.slow_wheel = false
        end
        if version < 7 then
            -- version 7 hides the bottom active-emote / NPC-count status banner by default
            settings.show_hud = false
        end
        if version < 8 then
            -- version 8 disables the emote wheel inside vehicles by default (avoids car radio conflicts)
            settings.wheel_in_vehicle = false
        end
        if version < 10 then
            -- version 10 keeps original LB/RB (L1/R1) wheel page buttons as default
            settings.pad_page_mode = "BUMPERS"
        end
    end
    if settings.pad_page_mode ~= "TRIGGERS" and settings.pad_page_mode ~= "BUMPERS" then
        settings.pad_page_mode = "BUMPERS"
    end
    settings.sync_radius = math.clamp(math.floor(settings.sync_radius), 10, 500)
    settings.sync_max = math.clamp(math.floor(settings.sync_max), 1, 500)
    settings.music_volume = math.clamp(settings.music_volume, 0.25, 2.0)
end

local function save_settings()
    settings.version = SETTINGS_VERSION
    pcall(vise.storage.set, "settings", settings)
end

load_settings()
save_settings()

-- ---------------------------------------------------------------------------
-- Catalog
-- ---------------------------------------------------------------------------

local function hash_of(value): number?
    if type(value) == "number" then
        return value
    end
    if type(value) ~= "string" or value == "" then
        return nil
    end
    if string.sub(value, 1, 2) == "0x" or string.sub(value, 1, 2) == "0X" then
        return tonumber(string.sub(value, 3), 16)
    end
    return vise.joaat(value)
end

local function slug(text: string): string
    local s = string.lower(text)
    s = string.gsub(s, "[^%w]+", "_")
    s = string.gsub(s, "^_+", "")
    s = string.gsub(s, "_+$", "")
    return s
end

-- GTA dances: the stand-in for an RDR2 emote with the same name on the Fortnite page,
-- or one of the dances by turns
local fallback_by_name = {}
local fallback_dances = {}
local function collect_dances(list)
    for _, cat in ipairs(list) do
        for _, e in ipairs(cat.emotes or {}) do
            local h = hash_of(e.hash or e.scenario)
            if h then
                local key = slug(tostring(e.label or ""))
                if fallback_by_name[key] == nil then
                    fallback_by_name[key] = h
                end
                if cat.party == true and #fallback_dances < 24 then
                    table.insert(fallback_dances, h)
                end
            end
        end
    end
end
if has_fn and type(FN_LIST) == "table" then
    collect_dances(FN_LIST)
end
if has_list and type(OLD_LIST) == "table" then
    collect_dances(OLD_LIST)
end

local rdr_emotes = {}
for i, e in ipairs(RDR) do
    -- PengVIn: the prop emote needs VISE to spawn its chair
    if e.is_experimental then
        continue
    end
    local label = tostring(e.label or e.id)
    local id = tostring(e.id)
    table.insert(rdr_emotes, {
        label = label,
        id = id,
        kind = "rdr",
        pose = id,
        party = true,
        loop = e.loops ~= false,
        intro_s = tonumber(e.intro_s) or 0,
        loop_s = tonumber(e.loop_s) or 0,
        walk = e.move == true,
        walk_speed = tonumber(e.move_speed) or 0,
        forward_only = e.forward_only ~= false,
        intro_wav = if e.intro_wav then RDR_DIR .. id .. "/intro.wav" else nil,
        loop_wav = if e.loop_wav then RDR_DIR .. id .. "/loop.wav" else nil,
        icon = RDR_DIR .. id .. "/icon.png",
        is_new = e.is_new == true,
        is_experimental = e.is_experimental == true,
        hash = fallback_by_name[slug(label)]
            or (if #fallback_dances > 0 then fallback_dances[(i - 1) % #fallback_dances + 1] else DEFAULT_DANCE),
    })
end

local function scenario_emotes(list)
    local out = {}
    for _, cat in ipairs(list) do
        local cat_emotes = {}
        for _, e in ipairs(cat.emotes or {}) do
            local label = tostring(e.label or e.scenario or "?")
            local h = hash_of(e.hash or e.scenario)
            if h then
                table.insert(cat_emotes, {
                    label = label,
                    id = tostring(e.id or e.scenario or slug(label)),
                    kind = "scenario",
                    hash = h,
                    party = if e.party ~= nil then e.party == true else cat.party == true,
                    loop = e.loop ~= false,
                    music = e.music,
                })
            end
        end
        table.insert(out, { title = string.upper(tostring(cat.label)), emotes = cat_emotes })
    end
    return out
end

local all_emotes = {}
local pages = {}        -- { title, emotes }

local function add_pages(title: string, list)
    local count = math.max(1, math.ceil(#list / SLOTS))
    for p = 1, count do
        local slice = {}
        for i = (p - 1) * SLOTS + 1, math.min(p * SLOTS, #list) do
            table.insert(slice, list[i])
            table.insert(all_emotes, list[i])
        end
        if #slice > 0 then
            table.insert(pages, { title = title, emotes = slice })
        end
    end
end

local function build_pages()
    all_emotes = {}
    pages = {}
    add_pages("EMOTES", rdr_emotes)
    if settings.extra_pages then
        for _, list in ipairs({ if has_fn then FN_LIST else nil, if has_list then OLD_LIST else nil }) do
            if type(list) == "table" then
                for _, cat in ipairs(scenario_emotes(list)) do
                    add_pages(cat.title, cat.emotes)
                end
            end
        end
    end
end

build_pages()
vise.log(TAG .. `{#all_emotes} emotes in {#pages} wheel pages`)

-- ---------------------------------------------------------------------------
-- Shared state (tick handlers write, the HUD reads)
-- ---------------------------------------------------------------------------

local ui = {
    wheel_open = false,
    page = 1,
    slot = nil :: number?,
    toast = "",
    toast_t = 0.0,
    playing = nil :: string?,
    walking = false,
    sync_count = 0,
    music_on = false,
}

local jobs = {}             -- queued work for the worker tick
local current = nil         -- emote the player is doing
local current_posed = false -- ... with its RDR2 body animation (false: a GTA dance)
local current_t = 0.0       -- seconds since it started
local last_emote = nil
local walking = false       -- walking emote: the walking version plays

type GuestState = {
    posed: boolean,
    retry_pose: boolean?,
    retry_at: number?,
    frozen: boolean?,
    freeze_at: number?,
    hp: number?,
    d2: number?,
}
local guests: { [string]: GuestState } = {}
local guest_list = {}       -- same handles, in order
local injured_until: { [string]: number } = {} -- cooldown for hit/run-over NPCs so they ragdoll/die naturally
local sync_emote = nil      -- what the guests dance
local sync_on = false       -- NPC sync (Y): guests keep dancing after you stop

local function toast(text: string)
    ui.toast = text
    ui.toast_t = 2.5
end

local function enqueue(job)
    if #jobs < 512 then
        table.insert(jobs, job)
    end
end

local ui_sound_cache: { [string]: string } = {}

local function ui_sound(name: string)
    if not settings.ui_sounds then
        return
    end
    local cached = ui_sound_cache[name]
    if cached then
        pcall(vise.audio.play, cached)
        return
    end
    -- the Fortnite wheel's own nav / play sounds when present, ours otherwise
    local fn_path = FN_DIR .. name .. ".wav"
    local ok, played = pcall(vise.audio.play, fn_path)
    if ok and played ~= false then
        ui_sound_cache[name] = fn_path
    else
        local ui_path = UI_DIR .. name .. ".wav"
        ui_sound_cache[name] = ui_path
        pcall(vise.audio.play, ui_path)
    end
end

-- ---------------------------------------------------------------------------
-- Natives (script tick only)
-- ---------------------------------------------------------------------------

local function call(name: string, sig: string, ...)
    return pcall(vise.native.call, name, sig, ...)
end

local function player_ped(): string?
    local ok, ped = call("PLAYER::PLAYER_PED_ID", "->h")
    if ok and vise.native.handle_valid(ped) then
        return ped
    end
    return nil
end

local function exists(h: string): boolean
    local ok, r = call("ENTITY::DOES_ENTITY_EXIST", "h->b", h)
    return ok and r == true
end

local function coords(h: string): (number?, number?, number?)
    local ok, x, y, z = call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", h, true)
    if ok then
        return x, y, z
    end
    return nil, nil, nil
end

local function heading(h: string): number
    local ok, r = call("ENTITY::GET_ENTITY_HEADING", "h->f32", h)
    if ok and type(r) == "number" and r == r then
        return r
    end
    return 0.0
end

local function flag(name: string, h: string): boolean
    local ok, r = call(name, "h->b", h)
    return ok and r == true
end

local function health(h: string): number?
    local ok, r = call("ENTITY::GET_ENTITY_HEALTH", "h->i32", h)
    if ok and type(r) == "number" then
        return r
    end
    return nil
end

local function in_vehicle(h: string, at_get_in: boolean?): boolean
    local ok, r = call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", h, at_get_in == true, false, false)
    return ok and r == true
end

local function can_emote(h: string): boolean
    return exists(h)
        and not flag("ENTITY::IS_ENTITY_DEAD", h)
        and not in_vehicle(h)
        and not flag("PED::IS_PED_RAGDOLL", h)
        and not flag("PED::IS_PED_FALLING", h)
        and not flag("PED::IS_PED_SWIMMING", h)
        and not flag("ENTITY::IS_ENTITY_IN_AIR", h)
        and not flag("PED::IS_PED_CLIMBING", h)
        and not flag("PED::_IS_PED_CLIMBING_LADDER", h)
end

-- Levels out any residual pitch/roll tilt (e.g. from lying on a beach towel/lounger or leaning)
local function level_upright(h: string): boolean
    local ok, rx, ry = call("ENTITY::GET_ENTITY_ROTATION", "h,i32->v3", h, 2)
    if ok and type(rx) == "number" and type(ry) == "number" and (math.abs(rx) > 0.08 or math.abs(ry) > 0.08) then
        call("ENTITY::SET_ENTITY_HEADING", "h,f32->", h, heading(h))
        return true
    end
    return false
end

local function is_attached_blocking(h: string): boolean
    return flag("ENTITY::IS_ENTITY_ATTACHED_TO_ANY_VEHICLE", h)
        or flag("ENTITY::IS_ENTITY_ATTACHED_TO_ANY_PED", h)
end

local function is_in_scenario(h: string): boolean
    return flag("PED::IS_PED_USING_ANY_SCENARIO", h)
        or flag("TASK::IS_PED_ACTIVE_IN_SCENARIO", h)
end

local function can_recruit_guest(h: string): boolean
    if not exists(h)
        or flag("ENTITY::IS_ENTITY_DEAD", h)
        or in_vehicle(h)
        or is_attached_blocking(h)
        or flag("PED::IS_PED_RAGDOLL", h)
        or flag("PED::IS_PED_FALLING", h)
        or flag("PED::IS_PED_SWIMMING", h)
        or flag("PED::IS_PED_CLIMBING", h)
        or flag("PED::_IS_PED_CLIMBING_LADDER", h)
    then
        return false
    end
    -- Allow NPCs sitting/lying on chairs, benches, loungers, or scenario props even if flagged in-air.
    if flag("ENTITY::IS_ENTITY_ATTACHED_TO_ANY_OBJECT", h) or is_in_scenario(h) then
        return true
    end
    return not flag("ENTITY::IS_ENTITY_IN_AIR", h)
end

-- Disables post-pose Arm IK and Head/Camera Look-At IK while a posed emote is playing
-- so rotating the camera cannot hijack or twist the character's arms and head.
local function set_ik_enabled(h: string, on: boolean)
    call("PED::SET_PED_CAN_ARM_IK", "h,b->", h, on)
    call("PED::SET_PED_CAN_HEAD_IK", "h,b->", h, on)
    call("PED::SET_PED_CAN_USE_AUTO_CONVERSATION_LOOKAT", "h,b->", h, on)
    if not on then
        call("TASK::TASK_CLEAR_LOOK_AT", "h->", h)
    end
end

-- Disables GTA VI ambient/fidget/gesture idle overlays on the player during posed emotes
-- so standing idle fidgets (after ~10-15s) never distort shoulder/forearm helper channels.
local function set_player_anim_lock(h: string, locked: boolean)
    call("PED::SET_PED_CAN_PLAY_AMBIENT_ANIMS", "h,b->", h, not locked)
    call("PED::SET_PED_CAN_PLAY_AMBIENT_BASE_ANIMS", "h,b->", h, not locked)
    call("PED::SET_PED_CAN_PLAY_GESTURE_ANIMS", "h,b->", h, not locked)
    if locked then
        call("PED::_RESET_PED_GESTURE_ANIMS", "h->", h)
        call("TASK::CLEAR_PED_SECONDARY_TASK", "h->", h)
    end
end

-- what ends the player's emote besides can_emote: fighting, shooting, jumping, climbing
local function busy(h: string): boolean
    return flag("PED::IS_PED_IN_MELEE_COMBAT", h)
        or flag("PED::IS_PED_SHOOTING", h)
        or flag("PED::IS_PED_JUMPING", h)
        or flag("PED::IS_PED_CLIMBING", h)
end

local function start_scenario(ped: string, hash: number): boolean
    local ok = call(
        "TASK::TASK_START_SCENARIO_IN_PLACE_HASH",
        "h,u32,i32,b,u32,f32,b->",
        ped, hash, -1, true, 0, heading(ped), false
    )
    return ok
end

local function clear_tasks(ped: string, immediate: boolean)
    if immediate then
        call("TASK::CLEAR_PED_TASKS_IMMEDIATELY", "h,b,b->", ped, false, false)
    else
        call("TASK::CLEAR_PED_TASKS", "h,b,b->", ped, false, false)
    end
end

local walk_mbr: number? = nil
local walk_rate_ov = 1.0

local function move_blend_for_speed(ped: string, speed: number): number
    local target = if speed > 0.05 then speed else WALK_SPEED
    local ok, mbr = call("PED::_PED_GET_MOVE_BLEND_RATIO_FOR_SPEED", "h,f32->f32", ped, target)
    if ok and type(mbr) == "number" and mbr == mbr and mbr > 0.05 and mbr <= 3.0 then
        return math.clamp(mbr, 1.0, 2.65)
    end
    return math.clamp(target / WALK_SPEED, 1.0, 2.60)
end

local function clear_walk(ped: string)
    call("PED::_CLEAR_PED_MAX_MOVE_BLEND_RATIO", "h->", ped)
    call("PED::_CLEAR_PED_MOVE_RATE_OVERRIDE", "h->", ped)
    call("PED::SET_PED_MOVE_RATE_OVERRIDE", "h,f32->", ped, 1.0)
    walk_mbr = nil
    walk_rate_ov = 1.0
end

local function prime_walk(ped: string, target_speed: number)
    local spd = if target_speed > 0.05 then target_speed else WALK_SPEED
    if spd <= WALK_SPEED then
        -- Keep full walk gait (1.0) so RAGE's step-up and slope locomotion stays smooth on
        -- uneven surfaces, and scale ground pace once via a constant move rate override.
        walk_mbr = 1.0
        walk_rate_ov = math.clamp(spd / WALK_SPEED, 0.45, 1.0)
    else
        -- Above walk speed: let RAGE's exact blend ratio set the jog pace with neutral 1.0 rate
        -- so ground speed matches the emote without double-scaling or speeding up the dance.
        walk_mbr = move_blend_for_speed(ped, spd)
        walk_rate_ov = 1.0
    end
    call("PED::SET_PED_MAX_MOVE_BLEND_RATIO", "h,f32->", ped, walk_mbr :: number)
    call("PED::SET_PED_MOVE_RATE_OVERRIDE", "h,f32->", ped, walk_rate_ov)
end

local function time_scale(v: number)
    call("MISC::SET_TIME_SCALE", "f32->", v)
end

-- GET_PED_NEARBY_PEDS writes a pointer to a managed script array:
-- +0x10 element count, +0x28 the 16-byte entity handles.
local function nearby_peds(ped: string): { string }
    local out = {}
    local cell = buffer.create(64)
    local ok = call("PED::GET_PED_NEARBY_PEDS", "h,buf,i32->", ped, cell, -1)
    if not ok then
        return out
    end
    local lo = buffer.readu32(cell, 0)
    local hi = buffer.readu32(cell, 4)
    local addr = hi * 4294967296 + lo
    if addr < 0x10000 then
        return out
    end
    local header = vise.memory.read(addr, 0x30)
    if not header then
        return out
    end
    local count = buffer.readu32(header, 0x10)
    if buffer.readu32(header, 0x14) ~= 0 or count == 0 or count > 512 then
        return out
    end
    local items = vise.memory.read(addr + 0x28, count * 16)
    if not items then
        return out
    end
    for i = 0, count - 1 do
        local h = buffer.readstring(items, i * 16, 16)
        if vise.native.handle_valid(h) then
            table.insert(out, h)
        end
    end
    return out
end

-- ---------------------------------------------------------------------------
-- Body animations: the vi-emotes-pose.asi plugin
-- ---------------------------------------------------------------------------

local pose = {
    ready = false,          -- the plugin answered
    music_ready = false,    -- v1.0.3+: built-in XAudio2 pausable music player
    hello_t = 0.0,
    hellos = 0,
}

local game_paused = false
local plugin_paused = false
local resume_grace_t = 0.0

local function is_game_paused(): boolean
    return game_paused or plugin_paused
end

local function set_pause_state(p: boolean)
    if game_paused == p then
        return
    end
    game_paused = p
    pcall(vise.events.emit, "vi_emotes:pose", { cmd = "pause", paused = if p then "1" else "0" })
end

local function hex_handle(h: string): string
    return (string.gsub(h, ".", function(c)
        return string.format("%02x", string.byte(c))
    end))
end

local function pose_usable(emote): boolean
    return emote ~= nil and emote.pose ~= nil and settings.use_pose and pose.ready
end

local function pose_play(ped: string, clip: string, opts: { [string]: string }?)
    if #ped ~= 16 then
        return
    end
    local msg = { cmd = "play", clip = clip, ped = hex_handle(ped) }
    if opts then
        for k, v in pairs(opts) do
            msg[k] = v
        end
    end
    pcall(vise.events.emit, "vi_emotes:pose", msg)
end

local function pose_stop(ped: string?)
    if ped and #ped == 16 then
        pcall(vise.events.emit, "vi_emotes:pose", { cmd = "stop", ped = hex_handle(ped) })
    elseif not ped then
        pcall(vise.events.emit, "vi_emotes:pose", { cmd = "stop" })
    end
end

local function tick_walk(ped: string, emote, is_walking: boolean)
    local spd = if emote.walk_speed and emote.walk_speed > 0.05 then emote.walk_speed else WALK_SPEED
    if not walk_mbr then
        prime_walk(ped, spd)
    end
    call("PED::SET_PED_MAX_MOVE_BLEND_RATIO", "h,f32->", ped, walk_mbr :: number)
    if is_walking then
        -- Constant move rate keeps slopes/stairs/sand smooth; clip playback stays 1.0x (on beat).
        call("PED::SET_PED_MOVE_RATE_OVERRIDE", "h,f32->", ped, walk_rate_ov)
    end
end

-- ---------------------------------------------------------------------------
-- Music: intro once, then the loop, heard from where the player (or the party) is
-- ---------------------------------------------------------------------------

local music = {
    id = nil :: number?,
    plugin = false,         -- true when played via vi-emotes-pose.asi XAudio2 (supports pause/resume)
    last_vol = -1.0,
    path = nil :: string?,  -- playing now
    next = nil :: string?,  -- after it ends (the loop)
    emote = nil,
    anchor = nil :: { number }?, -- a fixed place (NPC sync after you left) instead of the player
}
local missing_music = {}    -- [path] = true when play_at refused the file

local function music_paths(emote): { string }
    if emote.kind == "rdr" then
        local out = {}
        if emote.intro_wav then
            table.insert(out, emote.intro_wav)
        end
        if emote.loop_wav then
            table.insert(out, emote.loop_wav)
        end
        return out
    end
    if type(emote.music) == "string" and emote.music ~= "" then
        return { emote.music }
    end
    local paths = { MUSIC_DIR .. emote.id .. ".opus", MUSIC_DIR .. emote.id .. ".wav" }
    if emote.party then
        table.insert(paths, MUSIC_DIR .. "_ballo.opus")
        table.insert(paths, MUSIC_DIR .. "_ballo.wav")
    end
    return paths
end

local function music_stop()
    if music.plugin then
        pcall(vise.events.emit, "vi_emotes:pose", { cmd = "music_stop" })
        music.plugin = false
        music.last_vol = -1.0
    end
    if music.id then
        pcall(vise.audio.stop, music.id)
    end
    music.id = nil
    music.path = nil
    music.next = nil
    music.emote = nil
    music.anchor = nil
    ui.music_on = false
end

local function music_play(path: string, x: number, y: number, z: number): boolean
    if missing_music[path] then
        return false
    end
    local ok, id = pcall(vise.audio.play_at, path, x, y, z + 0.8,
        { near = 4, far = 45, volume = settings.music_volume * MUSIC_GAIN })
    if ok and id then
        music.id = id
        music.path = path
        ui.music_on = true
        vise.log(TAG .. "music: " .. path)
        return true
    end
    missing_music[path] = true
    return false
end

local function music_start(emote, x: number, y: number, z: number)
    music_stop()
    if not settings.music then
        return
    end
    music.emote = emote
    if emote.kind == "rdr" and pose.music_ready and (emote.intro_wav or emote.loop_wav) then
        local vol = settings.music_volume * MUSIC_GAIN
        music.plugin = true
        music.last_vol = vol
        music.path = emote.intro_wav or emote.loop_wav
        ui.music_on = true
        pcall(vise.events.emit, "vi_emotes:pose", {
            cmd = "music_play",
            intro = emote.intro_wav or "",
            loop = emote.loop_wav or "",
            loop_flag = if emote.loop then "1" else "0",
            vol = string.format("%.3f", vol),
        })
        vise.log(TAG .. "music: " .. tostring(music.path))
        return
    end
    local paths = music_paths(emote)
    if emote.kind == "rdr" then
        -- intro, then the loop over and over (the loop alone when there is no intro)
        if emote.intro_wav and emote.loop_wav then
            if music_play(emote.intro_wav, x, y, z) then
                music.next = emote.loop_wav
                return
            end
        end
        local loop = emote.loop_wav or emote.intro_wav
        if loop and music_play(loop, x, y, z) then
            music.next = loop
        end
        return
    end
    for _, path in ipairs(paths) do
        if music_play(path, x, y, z) then
            music.next = path
            return
        end
    end
end

local function music_tick(ped: string?)
    local okc, cx, cy, cz = call("CAMERA::GET_FINAL_RENDERED_CAM_COORD", "->v3")
    local okr, _, _, ch = call("CAMERA::GET_FINAL_RENDERED_CAM_ROT", "i32->v3", 2)
    if okc and okr then
        pcall(vise.audio.listener, cx, cy, cz, ch)
    end
    if not music.emote then
        return
    end
    local x, y, z
    if music.anchor then
        x, y, z = music.anchor[1], music.anchor[2], music.anchor[3]
    elseif ped then
        x, y, z = coords(ped)
    end
    if not x then
        return
    end
    if music.plugin then
        local atten = 1.0
        if okc and cx then
            local dx, dy, dz = (x :: number) - (cx :: number), (y :: number) - (cy :: number), ((z :: number) + 0.8) - (cz :: number)
            local dist = math.sqrt(dx * dx + dy * dy + dz * dz)
            if dist > 4.0 then
                atten = math.clamp(1.0 - (dist - 4.0) / 41.0, 0.0, 1.0)
                atten = atten * atten
            end
        end
        local vol = settings.music_volume * MUSIC_GAIN * atten
        if math.abs(vol - music.last_vol) > 0.01 then
            music.last_vol = vol
            pcall(vise.events.emit, "vi_emotes:pose", { cmd = "music_vol", vol = string.format("%.3f", vol) })
        end
        return
    end
    local ok, still = false, false
    if music.id then
        ok, still = pcall(vise.audio.playing, music.id)
    end
    if ok and still then
        pcall(vise.audio.move, music.id, x, y :: number, (z :: number) + 0.8)
    elseif music.next then
        -- the intro (or the loop) ended: the loop again
        local nxt = music.next :: string
        music.id = nil
        if not music_play(nxt, x, y :: number, z :: number) then
            music.next = nil
            ui.music_on = false
        end
    end
end

-- ---------------------------------------------------------------------------
-- Emote Props (spawns, ground-aligns, attaches & animates GTA VI world props)
-- ---------------------------------------------------------------------------

type PropDef = {
    models: { string },
    bone: string?,          -- nil = ped root (-1, flat on ground); or bone tag e.g. "SKEL_R_Hand"
    ox: number,
    oy: number,
    oz: number,
    ground_align: boolean?, -- measure exact wheel/bottom Z via PLACE_OBJECT_ON_GROUND_PROPERLY once
    seat_fwd: number?,      -- extra shift along chair's own facing direction (metres, + presses backrest into back)
    rx: number,
    ry: number,
    rz: number,             -- base rotation in degrees (converted to radians for GTA VI)
    track_hips: boolean?,   -- follow live SKEL_L_Thigh / SKEL_R_Thigh midpoint & yaw (zero timer drift!)
    seat_z_max: number?,    -- ped-local hip Z below which ped is seated (above = hold idle_yaw during jump-in)
    idle_yaw: number?,      -- waiting yaw (deg relative to ped forward) before ped lands on seat
    max_guests: number?,
}

local PROP_DEFS: { [string]: PropDef } = {
    officechariot = {
        models = {
            "prop_am_chair_office_01a",
            "prop_am_chair_office_01b",
            "prop_am_chair_office_04a",
            "prop_am_chair_office_03a",
            "prop_am_chair_office_07a",
        },
        bone = nil,
        ox = 0.0,
        oy = 0.0,
        oz = 0.0, -- anchored flat on the ground via ground_align (wheels touch ground)
        ground_align = true,
        seat_fwd = 0.0, -- centered under live thighs so backrest sits cleanly behind Jason's back without clipping
        rx = 0.0,
        ry = 0.0,
        rz = 180.0,
        track_hips = true,
        seat_z_max = -0.22,
        idle_yaw = -180.0,
        max_guests = 12,
    },
}

type PedPropState = {
    emote_id: string,
    def: PropDef,
    is_player: boolean,
    model_i: number,
    model_name: string?,
    model_hash: string?,
    stage: string,          -- "spawning" | "attached" | "failed"
    obj: string?,
    spawn_at: { number }?,
    spawn_t: number,
    tries: number,
    bone_idx: number,
    l_thigh_bone: number,
    r_thigh_bone: number,
    oz: number,
    last_dx: number,
    last_dy: number,
    last_yaw: number,
}

local prop_clock = 0.0
local prop_sweep_t = 0.0
local ped_props: { [string]: PedPropState } = {}
local prop_held: { [string]: string } = {}
local prop_dying: { [string]: boolean } = {}
local prop_orphans: { { at: { number }, model: string, t: number } } = {}
local prop_leftover: { { h: string, tries: number } } = {}
local prop_oz_cache: { [string]: number } = {}

local function prop_idle_pose(def: PropDef): (number, number, number)
    local yaw = def.idle_yaw or 0.0
    local dx, dy = 0.0, 0.0
    if def.seat_fwd and def.seat_fwd ~= 0.0 then
        local rad = math.rad(yaw)
        dx = -math.sin(rad) * def.seat_fwd
        dy = math.cos(rad) * def.seat_fwd
    end
    return dx, dy, yaw
end

local function prop_resolve_hip_bones(ped: string, st: PedPropState)
    if st.l_thigh_bone < 0 then
        local ok, b = call("PED::GET_PED_BONE_INDEX", "h,u32->i32", ped, vise.joaat("SKEL_L_Thigh"))
        if ok and type(b) == "number" and b >= 0 then
            st.l_thigh_bone = b
        end
    end
    if st.r_thigh_bone < 0 then
        local ok, b = call("PED::GET_PED_BONE_INDEX", "h,u32->i32", ped, vise.joaat("SKEL_R_Thigh"))
        if ok and type(b) == "number" and b >= 0 then
            st.r_thigh_bone = b
        end
    end
end

local function prop_live_pose(ped: string, st: PedPropState): (number, number, number)
    local def = st.def
    if not def.track_hips then
        return prop_idle_pose(def)
    end
    if st.l_thigh_bone < 0 or st.r_thigh_bone < 0 then
        prop_resolve_hip_bones(ped, st)
    end
    if st.l_thigh_bone < 0 or st.r_thigh_bone < 0 then
        return prop_idle_pose(def)
    end
    local okl, lwx, lwy, lwz = call("ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE", "h,i32->v3", ped, st.l_thigh_bone)
    local okr, rwx, rwy, rwz = call("ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE", "h,i32->v3", ped, st.r_thigh_bone)
    if not okl or not okr or type(lwx) ~= "number" or type(rwx) ~= "number" then
        return prop_idle_pose(def)
    end
    if (lwx == 0.0 and lwy == 0.0 and lwz == 0.0) or (rwx == 0.0 and rwy == 0.0 and rwz == 0.0) then
        return prop_idle_pose(def)
    end
    local oklo, lx, ly, lz = call("ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS", "h,v3->v3", ped, lwx, lwy, lwz)
    local okro, rx, ry, rz = call("ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS", "h,v3->v3", ped, rwx, rwy, rwz)
    if not oklo or not okro or type(lx) ~= "number" or type(rx) ~= "number" then
        return prop_idle_pose(def)
    end
    local vx = (rx :: number) - (lx :: number)
    local vy = (ry :: number) - (ly :: number)
    if vx * vx + vy * vy < 0.0025 then
        return prop_idle_pose(def)
    end
    local mz = ((lz :: number) + (rz :: number)) * 0.5
    if mz > (def.seat_z_max or -0.22) then
        -- Still standing / jumping onto the seat (or blending from another standing emote): hold chair calmly
        return prop_idle_pose(def)
    end
    local mx = math.clamp(((lx :: number) + (rx :: number)) * 0.5, -0.28, 0.28)
    local my = math.clamp(((ly :: number) + (ry :: number)) * 0.5, -0.28, 0.28)
    local yaw_rad = math.atan2(vy, vx)
    local dx, dy = mx, my
    if def.seat_fwd and def.seat_fwd ~= 0.0 then
        -- Facing unit vector in ped frame (+Y forward at yaw=0, +yaw CCW left): (-sin(yaw), cos(yaw))
        dx += -math.sin(yaw_rad) * def.seat_fwd
        dy += math.cos(yaw_rad) * def.seat_fwd
    end
    return dx, dy, math.deg(yaw_rad)
end

local function prop_delete_obj(h: string)
    if prop_held[h] then
        prop_held[h] = nil
    end
    if not exists(h) then
        prop_dying[h] = nil
        return
    end
    call("ENTITY::DETACH_ENTITY", "h,b,b->", h, false, false)
    call("OBJECT::DELETE_OBJECT", "buf->", buffer.fromstring(h))
    if exists(h) then
        prop_dying[h] = true
        table.insert(prop_leftover, { h = h, tries = 1 })
    else
        prop_dying[h] = nil
    end
end

local function prop_find_at(at: { number }, radius: number, model_hash: string): string?
    for _, mission in ipairs({ true, false }) do
        local ok, h = call("OBJECT::GET_CLOSEST_OBJECT_OF_TYPE", "v3,f32,u64,u64,b->h",
            at[1], at[2], at[3], radius, model_hash, 0, mission)
        if ok and type(h) == "string" and vise.native.handle_valid(h) and exists(h) and prop_held[h] == nil and not prop_dying[h] then
            local got, is_m = call("ENTITY::GET_ENTITY_MODEL", "h->u64", h)
            if got and type(is_m) == "string" and string.upper(is_m) == string.upper(model_hash) then
                return h
            end
        end
    end
    return nil
end

local function prop_pick_model(def: PropDef, start_i: number): (number?, string?, string?)
    for i = start_i, #def.models do
        local m = def.models[i]
        local h64 = vise.mm3_64(m)
        local ok, valid = call("STREAMING::IS_MODEL_VALID", "u64->b", h64)
        if ok and valid == true then
            call("STREAMING::REQUEST_MODEL", "u64->", h64)
            return i, m, h64
        end
    end
    return nil, nil, nil
end

local function prop_request_spawn(ped: string, st: PedPropState): boolean
    if not st.model_hash then
        return false
    end
    local px, py, pz = coords(ped)
    if not px then
        return false
    end
    local sx, sy, sz = px :: number, py :: number, (pz :: number) + 0.25
    local ok, queued = call("VISE::_CREATE_OBJECT", "u64,v3,b->i32", st.model_hash :: string, sx, sy, sz, false)
    if not ok or queued == 0 then
        return false
    end
    st.spawn_at = { sx, sy, sz }
    st.spawn_t = prop_clock
    st.tries += 1
    st.stage = "spawning"
    return true
end

local function prop_attach_now(ped: string, st: PedPropState, dx: number, dy: number, yaw_deg: number)
    if not st.obj then
        return
    end
    local d = st.def
    call(
        "ENTITY::ATTACH_ENTITY_TO_ENTITY",
        "h,h,i32,v3,v3,b,b,b,b,i32->",
        st.obj :: string,
        ped,
        st.bone_idx,
        d.ox + dx,
        d.oy + dy,
        st.oz,
        math.rad(d.rx),
        math.rad(d.ry),
        math.rad(yaw_deg),
        false,
        false,
        false,
        false,
        2
    )
    st.last_dx = dx
    st.last_dy = dy
    st.last_yaw = yaw_deg
end

local function prop_stop(ped: string)
    local st = ped_props[ped]
    if not st then
        return
    end
    ped_props[ped] = nil
    if st.obj then
        prop_delete_obj(st.obj)
    elseif st.stage == "spawning" and st.spawn_at and st.model_hash then
        table.insert(prop_orphans, { at = st.spawn_at, model = st.model_hash, t = prop_clock })
    end
end

local function prop_stop_all()
    local keys = {}
    for ped in pairs(ped_props) do
        table.insert(keys, ped)
    end
    for _, ped in ipairs(keys) do
        prop_stop(ped)
    end
end

local function prop_guest_count(): number
    local n = 0
    for _, st in pairs(ped_props) do
        if not st.is_player then
            n += 1
        end
    end
    return n
end

local function prop_start(ped: string, emote, is_player: boolean)
    local def = if emote and type(emote.id) == "string" then PROP_DEFS[emote.id] else nil
    if not def then
        prop_stop(ped)
        return
    end
    local existing = ped_props[ped]
    if existing and existing.emote_id == emote.id then
        existing.last_yaw = -99999.0
        return
    end
    prop_stop(ped)
    if not is_player and prop_guest_count() >= (def.max_guests or 12) then
        return
    end
    local mi, mname, mhash = prop_pick_model(def, 1)
    if not mi or not mhash then
        vise.log(TAG .. "prop: no valid GTA VI model for " .. emote.id)
        return
    end
    local bone_idx = -1
    if def.bone and def.bone ~= "" and def.bone ~= "root" then
        local okb, b = call("PED::GET_PED_BONE_INDEX", "h,u32->i32", ped, vise.joaat(def.bone))
        if okb and type(b) == "number" and b >= 0 then
            bone_idx = b
        end
    end
    local st: PedPropState = {
        emote_id = emote.id,
        def = def,
        is_player = is_player,
        model_i = mi,
        model_name = mname,
        model_hash = mhash,
        stage = "spawning",
        obj = nil,
        spawn_at = nil,
        spawn_t = prop_clock,
        tries = 0,
        bone_idx = bone_idx,
        l_thigh_bone = -1,
        r_thigh_bone = -1,
        oz = def.oz,
        last_dx = -99999.0,
        last_dy = -99999.0,
        last_yaw = -99999.0,
    }
    if def.track_hips then
        prop_resolve_hip_bones(ped, st)
    end
    ped_props[ped] = st
    prop_request_spawn(ped, st)
end

local function prop_tick(step: number)
    prop_clock += step
    local paused = is_game_paused()
    local dead_peds = {}
    for ped, st in pairs(ped_props) do
        if not exists(ped) then
            table.insert(dead_peds, ped)
        elseif st.stage == "spawning" then
            if st.spawn_at and st.model_hash then
                local found = prop_find_at(st.spawn_at, 0.45, st.model_hash)
                if found then
                    st.obj = found
                    prop_held[found] = ped
                    call("ENTITY::SET_ENTITY_COLLISION", "h,b,b,b->", found, false, false, false)
                    local oz = st.def.oz
                    if st.def.ground_align then
                        local okm, pm = call("ENTITY::GET_ENTITY_MODEL", "h->u64", ped)
                        local ckey = (if okm and type(pm) == "string" then pm else "ped") .. "|" .. (st.model_name or "")
                        local cached_oz = prop_oz_cache[ckey]
                        if cached_oz == nil then
                            local okp, placed = call("OBJECT::PLACE_OBJECT_ON_GROUND_PROPERLY", "h,b,b->b", found, false, false)
                            local _, _, cz = coords(found)
                            local _, _, pz = coords(ped)
                            if okp and placed and cz and pz then
                                local dz = (cz :: number) - (pz :: number)
                                if dz >= -1.08 and dz <= -0.92 then
                                    cached_oz = dz
                                    prop_oz_cache[ckey] = dz
                                    vise.log(TAG .. string.format("prop %s attached (ground_oz=%.3fm, thighs=%d/%d)", st.model_name or "?", dz, st.l_thigh_bone, st.r_thigh_bone))
                                else
                                    vise.log(TAG .. string.format("prop %s ground_oz=%.3fm out of flat range, using -1.01 (thighs=%d/%d)", st.model_name or "?", dz, st.l_thigh_bone, st.r_thigh_bone))
                                end
                            else
                                vise.log(TAG .. string.format("prop %s ground probe ok=%s placed=%s, using -1.01 (thighs=%d/%d)", st.model_name or "?", tostring(okp), tostring(placed), st.l_thigh_bone, st.r_thigh_bone))
                            end
                        end
                        oz = (cached_oz or -1.01) + st.def.oz
                    end
                    st.oz = oz
                    st.stage = "attached"
                    local dx, dy, rel_yaw = prop_live_pose(ped, st)
                    prop_attach_now(ped, st, dx, dy, st.def.rz + rel_yaw)
                elseif prop_clock - st.spawn_t > 3.5 then
                    table.insert(prop_orphans, { at = st.spawn_at, model = st.model_hash, t = prop_clock })
                    st.spawn_at = nil
                    if st.tries < 2 then
                        prop_request_spawn(ped, st)
                    else
                        local ni, nm, nh = prop_pick_model(st.def, st.model_i + 1)
                        if ni and nh then
                            st.model_i, st.model_name, st.model_hash, st.tries = ni, nm, nh, 0
                            prop_request_spawn(ped, st)
                        else
                            st.stage = "failed"
                            vise.log(TAG .. "prop spawn timed out for " .. st.emote_id)
                        end
                    end
                end
            else
                if not prop_request_spawn(ped, st) and prop_clock - st.spawn_t > 3.5 then
                    st.stage = "failed"
                end
            end
        elseif st.stage == "attached" then
            if not st.obj or not exists(st.obj :: string) then
                if st.obj then
                    prop_held[st.obj :: string] = nil
                    st.obj = nil
                end
                st.tries = 0
                prop_request_spawn(ped, st)
            elseif st.def.track_hips and not paused then
                local dx, dy, rel_yaw = prop_live_pose(ped, st)
                local yaw = st.def.rz + rel_yaw
                if math.abs(yaw - st.last_yaw) > 0.05
                    or math.abs(dx - st.last_dx) > 0.002
                    or math.abs(dy - st.last_dy) > 0.002
                then
                    prop_attach_now(ped, st, dx, dy, yaw)
                end
            end
        end
    end
    for _, ped in ipairs(dead_peds) do
        prop_stop(ped)
    end

    prop_sweep_t += step
    local sweep_iv = if #prop_orphans > 0 or #prop_leftover > 0 then 0.15 else 0.5
    if prop_sweep_t >= sweep_iv then
        prop_sweep_t = 0.0
        for i = #prop_orphans, 1, -1 do
            local e = prop_orphans[i]
            if prop_clock - e.t > 30.0 then
                table.remove(prop_orphans, i)
            else
                local late = prop_find_at(e.at, 0.45, e.model)
                if late then
                    prop_delete_obj(late)
                    table.remove(prop_orphans, i)
                end
            end
        end
        for i = #prop_leftover, 1, -1 do
            local e = prop_leftover[i]
            if not exists(e.h) or e.tries >= 6 then
                prop_dying[e.h] = nil
                table.remove(prop_leftover, i)
            else
                call("ENTITY::DETACH_ENTITY", "h,b,b->", e.h, false, false)
                call("OBJECT::DELETE_OBJECT", "buf->", buffer.fromstring(e.h))
                e.tries += 1
            end
        end
    end
end

-- ---------------------------------------------------------------------------
-- NPC sync
-- ---------------------------------------------------------------------------

local function lock_guest_state(h: string, on: boolean, posed: boolean?)
    call("PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS", "h,b->", h, on)
    call("PED::SET_PED_KEEP_TASK", "h,b->", h, on)
    call("PED::SET_PED_CAN_RAGDOLL_FROM_PLAYER_IMPACT", "h,b->", h, not on)
    if on then
        call("PED::SET_PED_ALERTNESS", "h,i32->", h, 0)
        if posed ~= false then
            call("PED::SET_PED_CAN_PLAY_AMBIENT_ANIMS", "h,b->", h, false)
            call("PED::SET_PED_CAN_PLAY_AMBIENT_BASE_ANIMS", "h,b->", h, false)
        end
    else
        call("PED::SET_PED_CAN_PLAY_AMBIENT_ANIMS", "h,b->", h, true)
        call("PED::SET_PED_CAN_PLAY_AMBIENT_BASE_ANIMS", "h,b->", h, true)
    end
end

local function start_on_guest(h: string, emote): (boolean, boolean)
    if pose_usable(emote) then
        call("TASK::TASK_STAND_STILL", "h,i32->", h, -1)
        set_ik_enabled(h, false)
        pose_play(h, emote.pose, { sync = "1" })
        prop_start(h, emote, false)
        return true, true
    end
    prop_stop(h)
    return start_scenario(h, emote.hash or DEFAULT_DANCE), false
end

local function release_guest(h: string)
    prop_stop(h)
    local g = guests[h]
    if g and g.posed then
        pose_stop(h)
    end
    if exists(h) then
        call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", h, false)
        set_ik_enabled(h, true)
        if not flag("ENTITY::IS_ENTITY_DEAD", h) and not flag("PED::IS_PED_RAGDOLL", h) and not in_vehicle(h) then
            clear_tasks(h, false)
        end
        lock_guest_state(h, false, true)
    end
end

local pool_peds: { string } = {}
local pool_peds_seen: { [string]: boolean } = {}
local last_sync_logged = -1

local function yield_tick()
    if type(vise.wait) == "function" then
        vise.wait(0)
    end
end

local function has_user_job(): boolean
    for _, j in ipairs(jobs) do
        if j.kind ~= "fallback" then
            return true
        end
    end
    return false
end

local function end_sync(allow_yield: boolean?)
    local to_release = guest_list
    local posed_map: { [string]: boolean } = {}
    for _, h in ipairs(to_release) do
        local g = guests[h]
        if g and g.posed then
            posed_map[h] = true
        end
    end
    guests = {}
    guest_list = {}
    injured_until = {}
    sync_emote = nil
    sync_on = false
    ui.sync_count = 0
    last_sync_logged = -1

    for idx, h in ipairs(to_release) do
        if not guests[h] then
            prop_stop(h)
            if posed_map[h] then
                pose_stop(h)
            end
            if exists(h) then
                call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", h, false)
                set_ik_enabled(h, true)
                if not flag("ENTITY::IS_ENTITY_DEAD", h) and not flag("PED::IS_PED_RAGDOLL", h) and not in_vehicle(h) then
                    clear_tasks(h, false)
                end
                lock_guest_state(h, false, true)
            end
        end
        if allow_yield and idx % 60 == 0 then
            yield_tick()
        end
    end
end

local function all_world_peds(ped: string, px: number, py: number, pz: number): { string }
    if pose.ready and #ped == 16 then
        pcall(vise.events.emit, "vi_emotes:pose", {
            cmd = "scan_peds",
            ped = hex_handle(ped),
            x = string.format("%.2f", px),
            y = string.format("%.2f", py),
            z = string.format("%.2f", pz),
            r = tostring(settings.sync_radius),
        })
    end
    local out = {}
    local seen: { [string]: boolean } = {}
    for _, h in ipairs(pool_peds) do
        if not seen[h] then
            seen[h] = true
            table.insert(out, h)
        end
    end
    for _, h in ipairs(nearby_peds(ped)) do
        if not seen[h] then
            seen[h] = true
            table.insert(out, h)
        end
    end
    return out
end

local sync_clock = 0.0
local recruit_t = 0.0

-- Returns true if the NPC was hit by a vehicle, took damage, ragdolled, or died:
-- in all of these cases they must be immediately unfrozen & released so they can be run over / die naturally.
local function guest_hurt_or_dead(h: string, g: GuestState?): boolean
    if flag("ENTITY::IS_ENTITY_DEAD", h)
        or flag("PED::IS_PED_RAGDOLL", h)
        or flag("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", h)
    then
        return true
    end
    local hp = health(h)
    if hp ~= nil and g ~= nil and g.hp ~= nil and hp < (g.hp :: number) - 1 then
        return true
    end
    return false
end

local function can_keep_guest(h: string, g: GuestState?): (boolean, boolean)
    if not exists(h) then
        return false, false
    end
    if guest_hurt_or_dead(h, g) then
        return false, true
    end
    if in_vehicle(h) or is_attached_blocking(h) or flag("PED::IS_PED_SWIMMING", h) then
        return false, false
    end
    return true, false
end

local function guest_broke_state(h: string, g: GuestState): boolean
    if flag("ENTITY::IS_ENTITY_ATTACHED_TO_ANY_OBJECT", h)
        or flag("PED::IS_PED_FLEEING", h)
        or flag("PED::IS_PED_IN_MELEE_COMBAT", h)
        or flag("PED::IS_PED_SHOOTING", h)
        or flag("PED::IS_PED_RUNNING_MOBILE_PHONE_TASK", h)
        or flag("TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION", h)
        or flag("TASK::IS_PED_WALKING", h)
        or flag("TASK::IS_PED_RUNNING", h)
        or flag("TASK::IS_PED_SPRINTING", h)
    then
        return true
    end
    if g.posed and is_in_scenario(h) then
        return true
    end
    return false
end

local function enforce_guest_lock(h: string, g: GuestState)
    if flag("ENTITY::IS_ENTITY_ATTACHED_TO_ANY_OBJECT", h) then
        call("ENTITY::DETACH_ENTITY", "h,b,b->", h, true, true)
    end
    if g.posed and is_in_scenario(h) then
        call("PED::SET_PED_SHOULD_PLAY_IMMEDIATE_SCENARIO_EXIT", "h->", h)
    end
    lock_guest_state(h, true, g.posed)
    call("TASK::CLEAR_PED_SECONDARY_TASK", "h->", h)
    clear_tasks(h, true)
    level_upright(h)
    call("ENTITY::SET_ENTITY_VELOCITY", "h,v3->", h, 0.0, 0.0, 0.0)
    if g.frozen then
        call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", h, true)
    end
    if g.posed then
        call("TASK::TASK_STAND_STILL", "h,i32->", h, -1)
        set_ik_enabled(h, false)
    elseif sync_emote then
        start_scenario(h, sync_emote.hash or DEFAULT_DANCE)
    end
end

-- Fast, non-yielding round-robin guest maintenance (stays well under VISE's 120k step budget
-- without ever blocking music, player input, or recruitment):
-- * Always checks the closest nearby guests (<= 45m) + a rolling slice of 45 guests per tick.
-- * Immediately unfreezes & releases any guest hit by a vehicle, hurt, ragdolled, or killed.
-- * Freezes detached/settling guests once grounded, retries fallback poses, and blocks AI overrides.
local watch_cursor = 1

local function maintain_one_guest(h: string, g: GuestState, px: number?, py: number?, pz: number?, r2: number, drop_r2: number): boolean
    local keep, hurt = can_keep_guest(h, g)
    local d2 = g.d2 or 0
    if keep and px then
        local gx, gy, gz = coords(h)
        if gx then
            local dx, dy, dz = gx - px, (gy :: number) - (py :: number), (gz :: number) - (pz :: number)
            d2 = dx * dx + dy * dy + dz * dz
            g.d2 = d2
            if current ~= nil and d2 > drop_r2 then
                keep = false
            end
        else
            keep = false
        end
    end
    if not keep then
        release_guest(h)
        guests[h] = nil
        if hurt then
            injured_until[h] = sync_clock + 8.0
        end
        return false
    end
    if not g.frozen and sync_clock >= (g.freeze_at or 0) then
        if not flag("ENTITY::IS_ENTITY_IN_AIR", h) or sync_clock >= (g.freeze_at or 0) + 1.2 then
            level_upright(h)
            call("ENTITY::SET_ENTITY_VELOCITY", "h,v3->", h, 0.0, 0.0, 0.0)
            call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", h, true)
            g.frozen = true
        end
    end
    if d2 <= 65 * 65 then
        if guest_broke_state(h, g) then
            enforce_guest_lock(h, g)
        elseif g.posed then
            set_ik_enabled(h, false)
        end
    end
    if not g.posed and g.retry_pose and sync_clock >= (g.retry_at or 0) and d2 <= r2 and pose_usable(sync_emote) then
        g.retry_at = sync_clock + RESCAN_INTERVAL
        clear_tasks(h, true)
        level_upright(h)
        local ok, posed = start_on_guest(h, sync_emote)
        if ok then
            g.posed = posed
            lock_guest_state(h, true, posed)
            if posed then
                g.retry_pose = false
            end
        end
    end
    return true
end

local function watch_guests(ped: string?)
    local n = #guest_list
    if n == 0 or not sync_emote then
        return
    end
    local px, py, pz = nil, nil, nil
    if ped then
        px, py, pz = coords(ped)
    end
    local r2 = settings.sync_radius * settings.sync_radius
    local drop_r = settings.sync_radius + 25
    local drop_r2 = drop_r * drop_r
    local near_r2 = 45 * 45

    local checked: { [string]: boolean } = {}
    local dropped = false

    -- 1) Always check nearby visible guests (within 45m, up to 35 closest)
    local near_done = 0
    for _, h in ipairs(guest_list) do
        local g = guests[h]
        if g and (g.d2 or 0) <= near_r2 then
            checked[h] = true
            if not maintain_one_guest(h, g, px, py, pz, r2, drop_r2) then
                dropped = true
            end
            near_done += 1
            if near_done >= 35 then
                break
            end
        end
    end

    -- 2) Rolling slice of 45 guests across the full crowd so all 500 guests stay fresh without lag
    local batch = math.min(n, 45)
    for _ = 1, batch do
        if watch_cursor > n then
            watch_cursor = 1
        end
        local h = guest_list[watch_cursor]
        watch_cursor += 1
        if h and not checked[h] then
            local g = guests[h]
            if g then
                checked[h] = true
                if not maintain_one_guest(h, g, px, py, pz, r2, drop_r2) then
                    dropped = true
                end
            else
                dropped = true
            end
        end
    end

    if dropped then
        local kept = {}
        for _, h in ipairs(guest_list) do
            if guests[h] then
                table.insert(kept, h)
            end
        end
        guest_list = kept
        ui.sync_count = #guest_list
    end
end

-- Fast, non-yielding area rescan & recruitment:
-- Recruits the closest 60 new NPCs immediately on frame 0; if more remain, schedules a quick
-- follow-up pass (0.08s) so huge crowds (400+) fill in under half a second with zero stalls.
local function recruit(ped: string)
    if not sync_emote then
        return
    end
    local px, py, pz = coords(ped)
    if not px then
        return
    end
    for ih, until_t in pairs(injured_until) do
        if sync_clock >= until_t then
            injured_until[ih] = nil
        end
    end
    local r2 = settings.sync_radius * settings.sync_radius

    -- Clean out any nil entries from guest_list
    local kept = {}
    for _, h in ipairs(guest_list) do
        if guests[h] then
            table.insert(kept, h)
        end
    end
    guest_list = kept

    -- Gather all eligible on-foot NPCs in range (skipping already-recruited guests immediately!)
    local scanned = all_world_peds(ped, px, py :: number, pz :: number)
    local candidates: { { h: string, d2: number } } = {}
    for _, h in ipairs(scanned) do
        if h ~= ped
            and not guests[h]
            and not (injured_until[h] and sync_clock < injured_until[h])
            and not flag("PED::IS_PED_A_PLAYER", h)
            and flag("PED::IS_PED_HUMAN", h)
            and can_recruit_guest(h)
        then
            local x, y, z = coords(h)
            if x then
                local dx, dy, dz = x - px, (y :: number) - py, (z :: number) - (pz :: number)
                local d2 = dx * dx + dy * dy + dz * dz
                if d2 <= r2 then
                    table.insert(candidates, { h = h, d2 = d2 })
                end
            end
        end
    end
    table.sort(candidates, function(a, b)
        return a.d2 < b.d2
    end)

    local recruited_now = 0
    local MAX_PER_PASS = 60
    for _, cand in ipairs(candidates) do
        if recruited_now >= MAX_PER_PASS then
            -- More NPCs still waiting in the area: grab the next batch almost immediately
            recruit_t = math.max(recruit_t, RESCAN_INTERVAL - 0.08)
            break
        end
        if #guest_list >= settings.sync_max then
            -- If full, evict the farthest guest when a noticeably closer NPC is right next to us
            local far_idx: number? = nil
            local far_d2 = cand.d2 + 100
            for gidx, gh in ipairs(guest_list) do
                local gg = guests[gh]
                local gd2 = if gg then (gg.d2 or 0) else 0
                if gd2 > far_d2 then
                    far_d2 = gd2
                    far_idx = gidx
                end
            end
            if not far_idx then
                break
            end
            local evicted = table.remove(guest_list, far_idx :: number) :: string
            release_guest(evicted)
            guests[evicted] = nil
        end
        local h = cand.h
        local was_attached_obj = flag("ENTITY::IS_ENTITY_ATTACHED_TO_ANY_OBJECT", h)
        local in_scen = is_in_scenario(h)
        lock_guest_state(h, true, pose_usable(sync_emote))
        call("ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY", "h->", h)
        if was_attached_obj then
            call("ENTITY::DETACH_ENTITY", "h,b,b->", h, true, true)
        end
        if in_scen then
            call("PED::SET_PED_SHOULD_PLAY_IMMEDIATE_SCENARIO_EXIT", "h->", h)
        end
        call("TASK::CLEAR_PED_SECONDARY_TASK", "h->", h)
        clear_tasks(h, true)
        local was_tilted = level_upright(h)
        call("ENTITY::SET_ENTITY_VELOCITY", "h,v3->", h, 0.0, 0.0, 0.0)
        local ok, posed = start_on_guest(h, sync_emote)
        if ok then
            local freeze_now = not was_attached_obj and not in_scen and not was_tilted and not flag("ENTITY::IS_ENTITY_IN_AIR", h)
            if freeze_now then
                call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", h, true)
            end
            guests[h] = {
                posed = posed,
                retry_pose = false,
                retry_at = 0,
                frozen = freeze_now,
                freeze_at = if freeze_now then 0 else sync_clock + 0.45,
                hp = health(h),
                d2 = cand.d2,
            }
            table.insert(guest_list, h)
            recruited_now += 1
        else
            lock_guest_state(h, false, true)
        end
    end
    ui.sync_count = #guest_list
    if ui.sync_count ~= last_sync_logged then
        last_sync_logged = ui.sync_count
        vise.log(TAG .. `sync: {ui.sync_count} dancing ({#scanned} world peds scanned)`)
    end
end

-- every guest switches to the new emote (closest first, batched every 60 guests)
local function switch_guests(emote)
    sync_emote = emote
    local snap = table.clone(guest_list)
    table.sort(snap, function(a, b)
        local ga, gb = guests[a], guests[b]
        return (if ga then (ga.d2 or 0) else 0) < (if gb then (gb.d2 or 0) else 0)
    end)
    for idx, h in ipairs(snap) do
        if sync_emote ~= emote then
            break
        end
        if guests[h] and exists(h) then
            local g = guests[h]
            local was_frozen = if g then g.frozen == true else false
            local freeze_at = if g then (g.freeze_at or 0) else 0
            local hp = if g then g.hp else health(h)
            local d2 = if g then g.d2 else 0
            if g and g.posed and not pose_usable(emote) then
                pose_stop(h)
            end
            clear_tasks(h, true)
            local _, posed = start_on_guest(h, emote)
            lock_guest_state(h, true, posed)
            guests[h] = {
                posed = posed,
                retry_pose = false,
                retry_at = 0,
                frozen = was_frozen,
                freeze_at = freeze_at,
                hp = hp,
                d2 = d2,
            }
        end
        if idx % 60 == 0 then
            yield_tick()
        end
    end
end

-- ---------------------------------------------------------------------------
-- Jobs (worker tick: may wait)
-- ---------------------------------------------------------------------------

local start_health = nil :: number?

local function stop_player(ped: string?)
    if ped then
        prop_stop(ped)
    end
    if ped and current then
        if current_posed then
            pose_stop(ped)
            set_ik_enabled(ped, true)
            set_player_anim_lock(ped, false)
            if walking or walk_mbr ~= nil then
                clear_walk(ped)
            end
        else
            clear_tasks(ped, false)
        end
    end
    current = nil
    current_posed = false
    walking = false
    ui.walking = false
    ui.playing = nil
end

local function do_play(emote, from_sync: boolean?)
    local ped = player_ped()
    if not ped then
        return
    end
    if not can_emote(ped) then
        toast("Cannot emote right now")
        return
    end
    if current and current_posed and (walking or walk_mbr ~= nil) then
        clear_walk(ped)
    end
    if current and not current_posed then
        clear_tasks(ped, true)
    end
    walking = false
    ui.walking = false

    local posed = pose_usable(emote)
    if posed then
        if not current then
            clear_tasks(ped, true)
        end
        set_player_anim_lock(ped, true)
        set_ik_enabled(ped, false)
        pose_play(ped, emote.pose)
        if emote.walk then
            prime_walk(ped, emote.walk_speed)
        end
        vise.log(TAG .. "pose: " .. emote.pose)
    else
        if current and current_posed then
            pose_stop(ped)
            set_ik_enabled(ped, true)
            set_player_anim_lock(ped, false)
        end
        if not start_scenario(ped, emote.hash or DEFAULT_DANCE) then
            current = nil
            ui.playing = nil
            music_stop()
            toast("Emote unavailable: " .. emote.label)
            return
        end
    end
    current = emote
    current_posed = posed
    current_t = 0
    if posed then
        prop_start(ped, emote, true)
    else
        prop_stop(ped)
    end
    start_health = health(ped)
    last_emote = emote
    ui.playing = emote.label
    ui_sound("play")
    local x, y, z = coords(ped)
    if x then
        music_start(emote, x, y :: number, z :: number)
    end

    if sync_on or #guest_list > 0 or (settings.party_auto and emote.party) then
        if sync_emote ~= emote or (not from_sync and #guest_list > 0) then
            switch_guests(emote)
        end
        sync_emote = emote
        if not from_sync then
            recruit(ped)
            recruit_t = math.max(recruit_t, RESCAN_INTERVAL - 0.15)
        end
    end
end

local function do_stop(everyone: boolean)
    local ped = player_ped()
    stop_player(ped)
    if everyone or (not sync_on and #guest_list == 0) then
        music_stop()
        end_sync(true)
    elseif music.emote and ped then
        -- Synced NPCs keep dancing until manually unlocked (Y or Reset): music stays with them
        local x, y, z = coords(ped)
        if x then
            music.anchor = { x, y :: number, z :: number }
        end
    end
end

local function do_reset()
    local ped = player_ped()
    prop_stop_all()
    pose_stop(nil)
    music_stop()
    time_scale(1.0)
    if ped then
        set_ik_enabled(ped, true)
        set_player_anim_lock(ped, false)
        clear_walk(ped)
        call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", ped, false)
        clear_tasks(ped, true)
        level_upright(ped)
    end
    current = nil
    current_posed = false
    walking = false
    ui.walking = false
    ui.playing = nil
    end_sync(true)
    toast("Emote stopped and reset")
end

local function do_sync()
    local ped = player_ped()
    if not ped then
        return
    end
    if sync_on or #guest_list > 0 then
        if not current then
            music_stop()
        end
        end_sync(true)
        if settings.show_hud then
            toast("NPC sync: OFF")
        end
        return
    end
    local emote = current or last_emote
    if not emote then
        toast("Play an emote first, then press " .. settings.sync_key)
        return
    end
    sync_on = true
    -- you dance it too, from the start, so everyone is in time
    do_play(emote, true)
    if current ~= emote then
        sync_on = false
        return
    end
    sync_emote = emote
    recruit(ped)
    recruit_t = math.max(recruit_t, RESCAN_INTERVAL - 0.15)
    if settings.show_hud then
        toast(`NPC sync: {ui.sync_count} dancing with you`)
    end
end

local function do_walk(on: boolean)
    local ped = player_ped()
    if not ped or not current or not current_posed or not current.walk then
        walking = false
        ui.walking = false
        return
    end
    if on then
        walking = true
        ui.walking = true
        if not walk_mbr then
            prime_walk(ped, current.walk_speed)
        end
        pose_play(ped, current.pose .. "_move", { keep_phase = "1" })
    else
        walking = false
        ui.walking = false
        call("PED::SET_PED_MOVE_RATE_OVERRIDE", "h,f32->", ped, 1.0)
        pose_play(ped, current.pose, { loop = "1", keep_phase = "1" })
    end
end

-- the plugin could not pose this ped: a GTA dance instead
local function do_fallback(h: string, clip: string, reason: string?)
    local ped = player_ped()
    if ped and h == ped then
        if current and current_posed and current.pose and string.sub(clip, 1, #current.pose) == current.pose then
            current_posed = false
            set_ik_enabled(ped, true)
            set_player_anim_lock(ped, false)
            if walking or walk_mbr ~= nil then
                clear_walk(ped)
            end
            walking = false
            ui.walking = false
            start_scenario(ped, current.hash or DEFAULT_DANCE)
            toast("Custom animation unavailable: GTA dance fallback")
        end
        return
    end
    local g = guests[h]
    if g and g.posed and sync_emote then
        pose_stop(h)
        g.posed = false
        if reason == "no_skel" or reason == "no_pass" or reason == "lost" or reason == "full" then
            g.retry_pose = true
            g.retry_at = sync_clock + RESCAN_INTERVAL
        end
        if exists(h) then
            set_ik_enabled(h, true)
            -- Clear TASK_STAND_STILL before starting fallback scenario so the NPC never freezes stiff
            clear_tasks(h, true)
            start_scenario(h, sync_emote.hash or DEFAULT_DANCE)
        end
    end
end

-- PengVIn: the host's settings page
vise.events.on("pengvin:settings", function(new: any)
    for k, v in pairs(new) do
        if DEFAULTS[k] ~= nil and type(v) == type(DEFAULTS[k]) then
            settings[k] = v
        end
    end
    settings.music_volume = math.clamp(settings.music_volume, 0.25, 2.0)
    if not settings.music then
        enqueue({ kind = "music_off" })
    end
end)
vise.events.on("pengvin:reset", function()
    enqueue({ kind = "reset" })
end)

local wheel_scroll = 0      -- pending mouse wheel notches from vi-emotes-pose.asi

vise.events.on("vi_emotes:pose_status", function(msg: any)
    if type(msg) ~= "table" then
        return
    end
    if msg.cmd == "ready" then
        if not pose.ready then
            vise.log(TAG .. "body animations: vi-emotes-pose " .. tostring(msg.version or "?"))
        end
        pose.ready = true
        pose.music_ready = msg.music == "1"
    elseif msg.cmd == "paused" then
        local was = plugin_paused
        plugin_paused = msg.value == "1"
        if was and not plugin_paused then
            resume_grace_t = 0.25
        end
    elseif msg.cmd == "wheel" then
        local d = tonumber(msg.delta)
        if ui.wheel_open and d and d ~= 0 then
            wheel_scroll += math.floor(d)
        end
    elseif msg.cmd == "peds" and type(msg.list) == "string" then
        if msg.first == "1" then
            pool_peds = {}
            pool_peds_seen = {}
        end
        for hex in string.gmatch(msg.list, "%x+") do
            if #hex == 32 then
                local h = string.gsub(hex, "%x%x", function(byte)
                    return string.char(tonumber(byte, 16) :: number)
                end)
                if vise.native.handle_valid(h) and not pool_peds_seen[h] then
                    pool_peds_seen[h] = true
                    table.insert(pool_peds, h)
                end
            end
        end
    elseif (msg.cmd == "prepared" and msg.ok == "0" or msg.cmd == "lost") and type(msg.ped) == "string" and #msg.ped == 32 then
        local h = string.gsub(msg.ped, "%x%x", function(byte)
            return string.char(tonumber(byte, 16) :: number)
        end)
        local rsn = if msg.cmd == "lost" then "lost" else tostring(msg.reason or "")
        enqueue({ kind = "fallback", ped = h, clip = tostring(msg.clip or ""), reason = rsn })
    end
end)

-- ---------------------------------------------------------------------------
-- VISE menu (Insert > Extensions & Custom Menus)
-- ---------------------------------------------------------------------------

local bridge = nil
local main_page = nil

local function radius_label(): string
    return `NPC sync radius: {settings.sync_radius} m  (press for +50)`
end

local function max_label(): string
    return `Max NPCs: {settings.sync_max}  (press for +50)`
end

local function volume_label(): string
    return `Music volume: {math.floor(settings.music_volume * 100 + 0.5)}%  (press for +25%)`
end

local PAD_BTN_LABELS: { [string]: string } = {
    DPAD_LEFT = "D-Pad Left",
    DPAD_RIGHT = "D-Pad Right",
    DPAD_UP = "D-Pad Up",
    DPAD_DOWN = "D-Pad Down",
    LB = "LB / L1",
    RB = "RB / R1",
    LT = "LT / L2",
    RT = "RT / R2",
    LS = "LS / L3",
    RS = "RS / R3",
    BACK = "Select / Share",
    TOUCHPAD = "Touchpad",
    A = "A / Cross",
    B = "B / Circle",
    X = "X / Square",
    Y = "Y / Triangle",
}

local REBIND_KB_KEYS: { string } = {
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "TAB", "CAPS", "LSHIFT", "RSHIFT", "LCTRL", "RCTRL", "LALT", "RALT",
    "MMB", "MOUSE4", "MOUSE5",
    "NUM0", "NUM1", "NUM2", "NUM3", "NUM4", "NUM5", "NUM6", "NUM7", "NUM8", "NUM9",
    "GRAVE", "MINUS", "EQUALS", "LBRACKET", "RBRACKET", "SEMICOLON", "APOSTROPHE",
    "COMMA", "PERIOD", "SLASH", "BACKSLASH", "HOME", "END", "DELETE", "PAGEUP", "PAGEDOWN",
}

local REBIND_PAD_BTNS: { string } = {
    "DPAD_LEFT", "DPAD_RIGHT", "DPAD_UP", "DPAD_DOWN",
    "LB", "RB", "LT", "RT", "LS", "RS",
    "BACK", "TOUCHPAD", "X", "Y", "B", "A",
}

local rebind_mode: string? = nil -- "kb" or "pad"
local rebind_t = 0.0
local rebind_arm_t = 0.0
local rebind_cooldown_t = 0.0

local function kb_bind_label(): string
    if rebind_mode == "kb" then
        return "Wheel key (KB/Mouse): [PRESS ANY KEY...]"
    end
    return `Wheel key (KB/Mouse): {settings.wheel_key}`
end

local function pad_bind_label(): string
    if rebind_mode == "pad" then
        return "Wheel button (Pad): [PRESS PAD BUTTON...]"
    end
    local pretty = PAD_BTN_LABELS[settings.pad_button] or settings.pad_button
    return `Wheel button (Pad): {pretty}`
end

local function pad_page_label(): string
    if settings.pad_page_mode == "BUMPERS" then
        return "Pad page buttons: LB / RB (L1 / R1)"
    end
    return "Pad page buttons: LT / RT (L2 / R2)"
end

local function refresh_bind_labels()
    if main_page then
        main_page:set_label("bind_kb", kb_bind_label())
        main_page:set_label("bind_pad", pad_bind_label())
    end
end

local function start_rebind(mode: string)
    rebind_mode = mode
    rebind_t = 8.0
    rebind_arm_t = 0.35
    refresh_bind_labels()
    if mode == "kb" then
        toast("Press any keyboard/mouse key for wheel (ESC cancels, BACKSPACE = B)")
    else
        toast("Press any controller button for wheel (ESC cancels, BACKSPACE = D-Pad Left)")
    end
end

if MenuBridge then
    local ok, err = pcall(function()
        bridge = MenuBridge.new()
        main_page = bridge:add_menu("vi_emotes", "VI Emotes", "Emote wheel, music, and NPC sync")
        main_page:add_action("stop", "Reset / Unstuck (stop all)", "Unstuck player, stop emote, music, and release all synced NPCs.", function()
            enqueue({ kind = "reset" })
        end)
        main_page:add_action("sync", "NPC sync (or press Y)", "Nearby NPCs dance your emote in sync with you.", function()
            enqueue({ kind = "sync" })
        end)
        main_page:add_toggle("use_pose", "Custom body animations", "Use retargeted animations (vi-emotes-pose plugin). Off: GTA dances.", settings.use_pose, function(on)
            settings.use_pose = on
            save_settings()
        end)
        main_page:add_toggle("party_auto", "Auto-join party mode", "Nearby NPCs automatically join when you dance without pressing Y.", settings.party_auto, function(on)
            settings.party_auto = on
            save_settings()
        end)
        main_page:add_toggle("music", "Emote music", "Play each emote's intro and loop music.", settings.music, function(on)
            settings.music = on
            save_settings()
            if not on then
                enqueue({ kind = "music_off" })
            end
        end)
        main_page:add_action("volume", volume_label(), "From 25% to 200%.", function()
            settings.music_volume = if settings.music_volume >= 2.0 then 0.25 else settings.music_volume + 0.25
            save_settings()
            main_page:set_label("volume", volume_label())
        end)
        main_page:add_toggle("ui_sounds", "Wheel UI sounds", "Navigation ticks and activation sound.", settings.ui_sounds, function(on)
            settings.ui_sounds = on
            save_settings()
        end)
        main_page:add_toggle("slow_wheel", "Slow motion on wheel", "Slows down time while the emote wheel is open.", settings.slow_wheel, function(on)
            settings.slow_wheel = on
            save_settings()
        end)
        main_page:add_toggle("show_hud", "Show status HUD", "Show bottom popup with active emote, dancing NPC count, and sync notifications.", settings.show_hud, function(on)
            settings.show_hud = on
            save_settings()
        end)
        main_page:add_toggle("wheel_in_vehicle", "Wheel in vehicles", "Allow opening the emote wheel while inside vehicles (off by default so it does not interfere with the car radio).", settings.wheel_in_vehicle, function(on)
            settings.wheel_in_vehicle = on
            save_settings()
        end)
        main_page:add_toggle("quick_tap", "Quick-tap emote", "Tap the wheel button to stop the active emote or replay the last emote (OFF = hold-only wheel).", settings.quick_tap, function(on)
            settings.quick_tap = on
            save_settings()
        end)
        main_page:add_action("bind_kb", kb_bind_label(), "Press Enter, then press any keyboard or mouse button (ESC cancels, BACKSPACE resets to B).", function()
            start_rebind("kb")
        end)
        main_page:add_action("bind_pad", pad_bind_label(), "Press Enter, then press any controller button (ESC cancels, BACKSPACE resets to D-Pad Left).", function()
            start_rebind("pad")
        end)
        main_page:add_action("pad_page", pad_page_label(), "Switch wheel page buttons between LT/RT (L2/R2, avoids VISE L1+Left & Kerosene R1+Left conflicts) and LB/RB (L1/R1).", function()
            settings.pad_page_mode = if settings.pad_page_mode == "BUMPERS" then "TRIGGERS" else "BUMPERS"
            save_settings()
            main_page:set_label("pad_page", pad_page_label())
        end)
        main_page:add_toggle("cancel_on_move", "Movement cancels emote", "A, S, D, SPACE stop the emote (W walks during traversal emotes).", settings.cancel_on_move, function(on)
            settings.cancel_on_move = on
            save_settings()
        end)
        main_page:add_toggle("extra_pages", "Extra wheel pages", "Append GTA scenario dances and legacy pages at the end of the wheel.", settings.extra_pages, function(on)
            settings.extra_pages = on
            save_settings()
            build_pages()
            ui.page = 1
            ui.slot = nil
        end)
        main_page:add_action("radius", radius_label(), "From 50 to 500 metres.", function()
            settings.sync_radius = if settings.sync_radius >= 500 then 50 else math.min(500, settings.sync_radius + 50)
            save_settings()
            main_page:set_label("radius", radius_label())
        end)
        main_page:add_action("max", max_label(), "From 50 to 500 NPCs.", function()
            settings.sync_max = if settings.sync_max >= 500 then 50 else math.min(500, settings.sync_max + 50)
            save_settings()
            main_page:set_label("max", max_label())
        end)

        -- the emotes, 20 to a page
        local per = 20
        for p = 1, math.ceil(#rdr_emotes / per) do
            local first, last = (p - 1) * per + 1, math.min(p * per, #rdr_emotes)
            local page = bridge:add_menu(`vi_emotes_rdr_{p}`, `VI Emotes: {first}-{last}`, "")
            for i = first, last do
                local emote = rdr_emotes[i]
                local new_tag = if emote.is_experimental then "  [EXP]" elseif emote.is_new then "  [NEW]" else ""
                local mark = if emote.walk then "  (W)" else ""
                page:add_action(`e{i}`, emote.label .. new_tag .. mark, "", function()
                    enqueue({ kind = "play", emote = emote })
                end)
            end
        end
        bridge:sync(true)
    end)
    if not ok then
        vise.log(TAG .. "VISE menu pages not added: " .. tostring(err))
        bridge = nil
    end
end

-- ---------------------------------------------------------------------------
-- Input tick (never waits)
-- ---------------------------------------------------------------------------

local hold_t = 0.0
local hold_down = false
local wheel_cancelled = false
local block_grace_t = 0.0
local sync_t = 0.0

-- Game PAD:: control hashes (verified on build 1.0.2.1 in scripts/lib/ui_kit_game.luau)
-- so PlayStation DualSense / DualShock and any controller the game reads work natively,
-- not only XInput pads seen by vise.input.pad_*.
-- PengVIn: empty, because its keyboard layer presses these controls too and the host reads every pad.
local GAME_PAD_BTNS: { [string]: { number } } = {}
local GAME_PAD_TRIGGERS: { [string]: { number } } = {}
local GAME_PAD_AXES: { [string]: { hashes: { number }, invert: boolean } } = {}

-- Gameplay controls suppressed each tick while the emote wheel is open so L1/R1,
-- Circle/B, Triangle/Y and Right Stick do not open the weapon wheel, punch or spin the camera.
local WHEEL_BLOCK: { number } = {
    0xAC4BD4F1, -- weapon wheel (L1/LB)
    0xDE794E3E, -- cover (R1/RB)
    0xE30CD707, -- reload (Circle/B)
    0xB2F377E8, -- melee (Circle/B)
    0xCEFD9220, -- enter vehicle (Triangle/Y)
    0x07CE1E61, -- attack
    0xF84FA74F, -- aim
    0xD9D0E1C0, -- jump
    0xD0842EDF, -- next weapon
    0xF78D7337, -- previous weapon
    0x972F8D1E, -- character wheel
    0x4CF871D0, -- phone
    0x0F39B3D4, -- radar mode
    0xB73BCA77, -- context
    0xF19BE385, -- context secondary
    0xF6BB7378, -- interact
    0xA987235F, -- look LR (camera)
    0xD2047988, -- look UD (camera)
}

local pad_prev: { [string]: boolean } = {}
local pad_now: { [string]: boolean } = {}

local function key_down(name: string): boolean
    local ok, r = pcall(vise.input.is_down, name)
    return ok and r == true
end

local function key_pressed(name: string): boolean
    local ok, r = pcall(vise.input.just_pressed, name)
    return ok and r == true
end

local function pad_down(name: string): boolean
    local ok, r = pcall(vise.input.pad_is_down, name)
    if ok and r == true then
        return true
    end
    if name == "LT" or name == "RT" then
        local oka, ax = pcall(vise.input.pad_axis, name)
        if oka and type(ax) == "number" and ax > 0.45 then
            return true
        end
    end
    local hashes = GAME_PAD_BTNS[name]
    if hashes and vise.native.available() then
        for _, h in ipairs(hashes) do
            local okc, down = call("PAD::IS_CONTROL_PRESSED", "i32,u32->b", 0, h)
            if okc and down == true then
                return true
            end
        end
    end
    local thashes = GAME_PAD_TRIGGERS[name]
    if thashes and vise.native.available() then
        for _, h in ipairs(thashes) do
            local okc, v = call("PAD::GET_CONTROL_UNBOUND_NORMAL", "i32,u32->f32", 0, h)
            if okc and type(v) == "number" and v == v and v > 0.45 then
                return true
            end
        end
    end
    return false
end

local function poll_pad_edges()
    for _, btn in ipairs({ "LB", "RB", "LT", "RT", "B", "X", "Y" }) do
        pad_prev[btn] = pad_now[btn] == true
        pad_now[btn] = pad_down(btn)
    end
end

local function pad_pressed(name: string): boolean
    local ok, r = pcall(vise.input.pad_just_pressed, name)
    if ok and r == true then
        return true
    end
    return pad_now[name] == true and pad_prev[name] ~= true
end

local function pad_axis(name: string): number
    local ok, r = pcall(vise.input.pad_axis, name)
    if ok and type(r) == "number" and math.abs(r) > 0.05 then
        return r
    end
    local spec = GAME_PAD_AXES[name]
    if spec and vise.native.available() then
        local best = 0.0
        for _, h in ipairs(spec.hashes) do
            local okc, v = call("PAD::GET_CONTROL_NORMAL", "i32,u32->f32", 0, h)
            if not okc or type(v) ~= "number" or math.abs(v) < 0.01 then
                okc, v = call("PAD::GET_CONTROL_UNBOUND_NORMAL", "i32,u32->f32", 0, h)
            end
            if okc and type(v) == "number" and v == v and math.abs(v) > math.abs(best) then
                best = v
            end
        end
        if math.abs(best) > 0.01 then
            return if spec.invert then -best else best
        end
    end
    return 0.0
end

local function block_wheel_controls()
    if not vise.native.available() then
        return
    end
    for _, h in ipairs(WHEEL_BLOCK) do
        call("PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, false)
    end
end

local function page_slots(): number
    local page = pages[ui.page]
    return if page then #page.emotes else 0
end

local function select_slot(slot: number?)
    if slot ~= ui.slot then
        ui.slot = slot
        if slot then
            ui_sound("nav")
        end
    end
end

local function change_page(delta: number)
    if #pages == 0 then
        return
    end
    ui.page = ((ui.page - 1 + delta) % #pages) + 1
    ui_sound("nav")
    if ui.slot and ui.slot > page_slots() then
        ui.slot = nil
    end
end

local function open_wheel(open: boolean)
    if ui.wheel_open == open then
        return
    end
    ui.wheel_open = open
    wheel_scroll = 0
    if open then
        -- settle pad buttons so anything already held when opening does not trigger at once
        for _, btn in ipairs({ "LB", "RB", "LT", "RT", "B", "X", "Y" }) do
            local d = pad_down(btn)
            pad_now[btn] = d
            pad_prev[btn] = d
        end
    else
        block_grace_t = 0.20
    end
    pcall(vise.events.emit, "vi_emotes:pose", { cmd = "wheel", open = if open then "1" else "0" })
    if settings.slow_wheel then
        enqueue({ kind = "time", scale = if open then 0.3 else 1.0 })
    end
end

local function wheel_input()
    poll_pad_edges()
    local reset_kb = settings.wheel_key ~= "R" and key_pressed("R")
    local reset_pad = settings.pad_button ~= "X" and pad_pressed("X")
    if reset_kb or reset_pad then
        open_wheel(false)
        wheel_cancelled = true
        pose_stop(nil)
        music_stop()
        jobs = {}
        enqueue({ kind = "reset" })
        return
    end
    if settings.pad_button ~= "B" and pad_pressed("B") then
        open_wheel(false)
        wheel_cancelled = true
        return
    end
    if key_pressed(settings.sync_key) or (settings.pad_button ~= "Y" and pad_pressed("Y")) then
        toast("Crowd sync is not in the PengVIn version yet")
    end
    if wheel_scroll ~= 0 then
        -- Fortnite convention: scroll down (negative delta) = next page (+1), scroll up = previous (-1)
        change_page(-wheel_scroll)
        wheel_scroll = 0
    end
    local pad_prev_btn = if settings.pad_page_mode == "BUMPERS" then "LB" else "LT"
    local pad_next_btn = if settings.pad_page_mode == "BUMPERS" then "RB" else "RT"
    if key_pressed("COMMA") or key_pressed("PAGEUP") or (settings.pad_button ~= pad_prev_btn and pad_pressed(pad_prev_btn)) then
        change_page(-1)
    end
    if key_pressed("PERIOD") or key_pressed("PAGEDOWN") or (settings.pad_button ~= pad_next_btn and pad_pressed(pad_next_btn)) then
        change_page(1)
    end
    local n = page_slots()
    for i = 1, math.min(n, SLOTS) do
        if key_pressed(tostring(i)) then
            select_slot(i)
        end
    end
    if key_pressed("0") then
        select_slot(nil)
    end
    local rx, ry = pad_axis("RX"), pad_axis("RY")
    if rx * rx + ry * ry > 0.36 and n > 0 then
        local a = math.atan2(rx, ry) -- 0 at the top, clockwise
        if a < 0 then
            a += 2 * math.pi
        end
        local slot = math.floor((a + math.pi / SLOTS) / (2 * math.pi / SLOTS)) % SLOTS + 1
        if slot <= n then
            select_slot(slot)
        end
    end
    block_wheel_controls()
end

-- "forward" (W, or the left stick) and "other" moves (A, S, D, SPACE)
local function move_keys(): (boolean, boolean)
    local fwd = key_down("W")
    local other = key_down("A") or key_down("S") or key_down("D") or key_down("SPACE")
    local lx, ly = pad_axis("LX"), pad_axis("LY")
    if lx * lx + ly * ly > 0.25 then
        fwd = true -- the stick walks the way it points, like Fortnite
    end
    return fwd, other
end

local move_t = 0.0
local still_t = 0.0
local walk_asked = false    -- a walk job is queued or done (the worker owns `walking`)

local function ask_stop()
    move_t += 1 / 60
    if move_t > 0.12 then
        move_t = 0
        enqueue({ kind = "stop", everyone = false })
    end
end

vise.on_tick(function(dt: number)
    local step = if dt > 0 and dt < 0.5 then dt else 1 / 60

    if ui.toast_t > 0 then
        ui.toast_t -= step
    end
    local wheel_blocked_vehicle = false
    if not settings.wheel_in_vehicle and vise.native.available() then
        local ped = player_ped()
        if ped and in_vehicle(ped, true) then
            wheel_blocked_vehicle = true
        end
    end

    -- PengVIn: radios out in the world also open with D-pad Left. While their menu shows, the
    -- wheel stays shut and nothing is blocked, or the blocked controls would close the menu.
    local okr, radio_menu = pcall(vise.pengvin.radio_menu_open)
    radio_menu = okr and radio_menu == true

    if block_grace_t > 0 then
        if wheel_blocked_vehicle or radio_menu then
            block_grace_t = 0
        else
            block_grace_t -= step
            if not ui.wheel_open then
                block_wheel_controls()
            end
        end
    end

    if bridge then
        bridge:poll()
        sync_t += step
        if sync_t >= 0.25 and bridge:is_dirty() then
            sync_t = 0
            bridge:sync(false)
        end
    end

    -- Ignore gameplay keys/pad while the game is paused or right after closing the Pause Menu
    -- so pressing B/Circle/ESC or navigating with WASD/stick never cancels the emote or jams the wheel.
    if dt > 0.35 then
        resume_grace_t = math.max(resume_grace_t, 0.25)
    end
    if is_game_paused() then
        if ui.wheel_open then
            open_wheel(false)
        end
        hold_down = false
        hold_t = 0
        move_t = 0
        still_t = 0
        resume_grace_t = 0.25
        return
    end
    if resume_grace_t > 0 then
        resume_grace_t -= step
        hold_down = false
        hold_t = 0
        move_t = 0
        still_t = 0
        return
    end

    if rebind_mode ~= nil then
        if ui.wheel_open then
            open_wheel(false)
        end
        hold_down = false
        hold_t = 0
        rebind_t -= step
        if rebind_arm_t > 0 then
            rebind_arm_t -= step
        elseif key_pressed("ESC") or rebind_t <= 0 then
            rebind_mode = nil
            rebind_cooldown_t = 0.25
            refresh_bind_labels()
            toast("Keybind change cancelled")
        elseif key_pressed("BACKSPACE") then
            if rebind_mode == "kb" then
                settings.wheel_key = DEFAULTS.wheel_key
                toast("Wheel key reset to " .. settings.wheel_key)
            else
                settings.pad_button = DEFAULTS.pad_button
                toast("Wheel button reset to " .. (PAD_BTN_LABELS[settings.pad_button] or settings.pad_button))
            end
            save_settings()
            rebind_mode = nil
            rebind_cooldown_t = 0.35
            refresh_bind_labels()
        elseif rebind_mode == "kb" then
            for _, k in ipairs(REBIND_KB_KEYS) do
                if key_pressed(k) then
                    settings.wheel_key = k
                    save_settings()
                    rebind_mode = nil
                    rebind_cooldown_t = 0.35
                    refresh_bind_labels()
                    toast("Wheel key set to: " .. k)
                    break
                end
            end
        elseif rebind_mode == "pad" then
            for _, btn in ipairs(REBIND_PAD_BTNS) do
                if pad_down(btn) then
                    settings.pad_button = btn
                    save_settings()
                    rebind_mode = nil
                    rebind_cooldown_t = 0.35
                    refresh_bind_labels()
                    toast("Wheel button set to: " .. (PAD_BTN_LABELS[btn] or btn))
                    break
                end
            end
        end
        return
    end
    if rebind_cooldown_t > 0 then
        rebind_cooldown_t -= step
        hold_down = false
        hold_t = 0
        return
    end

    if wheel_blocked_vehicle then
        if ui.wheel_open then
            open_wheel(false)
            block_grace_t = 0
        end
        hold_down = false
        hold_t = 0
        wheel_cancelled = false
    else
        local down = key_down(settings.wheel_key) or pad_down(settings.pad_button)
        if down then
            if not hold_down then
                hold_down = true
                hold_t = 0
                wheel_cancelled = false
            end
            hold_t += step
            if radio_menu then
                -- PengVIn: this press is the radio's; close without playing anything
                if not wheel_cancelled then
                    vise.log(TAG .. "radio menu open: the wheel stays shut for this press")
                end
                wheel_cancelled = true
                if ui.wheel_open then
                    open_wheel(false)
                    block_grace_t = 0
                end
            end
            if not ui.wheel_open and not wheel_cancelled and hold_t >= HOLD_OPEN_S then
                open_wheel(true)
                ui.slot = nil
                ui_sound("open")
            end
            if ui.wheel_open then
                wheel_input()
            end
        elseif hold_down then
            hold_down = false
            if ui.wheel_open then
                open_wheel(false)
                local page = pages[ui.page]
                local emote = if page and ui.slot then page.emotes[ui.slot] else nil
                if emote then
                    walk_asked = false
                    enqueue({ kind = "play", emote = emote })
                end
            elseif not wheel_cancelled and hold_t < HOLD_OPEN_S and settings.quick_tap then
                if current then
                    enqueue({ kind = "stop", everyone = false })
                elseif last_emote then
                    walk_asked = false
                    enqueue({ kind = "play", emote = last_emote })
                end
            end
        end
    end

    if not current then
        walk_asked = false
    elseif settings.cancel_on_move and not ui.wheel_open then
        local fwd, other = move_keys()
        local can_walk = current.walk and current_posed
        if other and (not can_walk or current.forward_only) then
            ask_stop()
        elseif fwd and not can_walk then
            ask_stop()
        elseif (fwd or other) and can_walk then
            move_t = 0
            still_t = 0
            if not walk_asked then
                walk_asked = true
                enqueue({ kind = "walk", on = true })
            end
        else
            move_t = 0
            if walk_asked then
                still_t += step
                if still_t > 0.07 then
                    still_t = 0
                    walk_asked = false
                    enqueue({ kind = "walk", on = false })
                end
            end
        end
    end
end)

-- ---------------------------------------------------------------------------
-- Worker tick (runs natives, may wait)
-- ---------------------------------------------------------------------------

-- Dedicated non-yielding music tick (script thread only):
-- When vi-emotes-pose.asi v1.0.4+ is loaded, its OS-level pause watcher reads GTA VI's live
-- engine & audio pause flags directly so BOTH XAudio2 music and animations freeze instantly even
-- while the game's script VM is suspended during the Pause Menu.
vise.on_tick(function()
    if not vise.native.available() then
        return
    end
    if not pose.ready then
        local ok_pf, pf = call("MISC::_GET_PAUSE_STATE_FLAGS", "->i32")
        local ok_ft, ft = call("MISC::GET_FRAME_TIME", "->f32")
        local paused_now = (ok_pf and type(pf) == "number" and pf ~= 0)
            or (ok_ft and type(ft) == "number" and ft <= 0.0001)
        if paused_now ~= game_paused then
            set_pause_state(paused_now)
        end
    elseif game_paused then
        set_pause_state(false)
    end
    if not is_game_paused() then
        music_tick(player_ped())
    end
end)

local check_t = 0.0

vise.on_tick(function(dt: number)
    if not vise.native.available() then
        jobs = {}
        return
    end
    local step = if dt > 0 and dt < 0.5 then dt else 1 / 60

    -- ask the plugin whether it is there (it answers vi_emotes:pose_status "ready")
    if not pose.ready and pose.hellos < 10 then
        pose.hello_t -= step
        if pose.hello_t <= 0 then
            pose.hello_t = 2.0
            pose.hellos += 1
            pcall(vise.events.emit, "vi_emotes:pose", { cmd = "hello" })
            if pose.hellos == 10 then
                vise.log(TAG .. "vi-emotes-pose plugin not found: GTA dances instead of the RDR2 animations")
            end
        end
    end

    local processed = 0
    while #jobs > 0 do
        local job = table.remove(jobs, 1)
        if job.kind == "play" then
            do_play(job.emote)
        elseif job.kind == "stop" then
            do_stop(job.everyone == true)
        elseif job.kind == "reset" then
            do_reset()
        elseif job.kind == "sync" then
            do_sync()
        elseif job.kind == "walk" then
            do_walk(job.on == true)
        elseif job.kind == "fallback" then
            do_fallback(job.ped, job.clip, job.reason)
        elseif job.kind == "time" then
            time_scale(job.scale)
        elseif job.kind == "music_off" then
            music_stop()
        end
        processed += 1
        if processed % 40 == 0 and #jobs > 0 then
            yield_tick()
        end
    end

    local ped = player_ped()
    prop_tick(step)
    if is_game_paused() then
        return
    end

    if current and ped then
        current_t += step
        if current_posed then
            set_ik_enabled(ped, false)
        end
        if current.walk and current_posed then
            tick_walk(ped, current, walking)
        end
        -- one-shot emotes (RDR2 mod: loops=0) end with their intro (or one pass of the loop)
        local one_shot = if current.intro_s > 0 then current.intro_s else current.loop_s
        if not current.loop and current.kind == "rdr" and current_t > one_shot + 0.1 then
            do_stop(false)
        end
    end

    check_t += step
    if check_t >= 0.15 then
        check_t = 0
        if current and ped then
            if current_posed then
                set_player_anim_lock(ped, true)
            end
            local hp = health(ped)
            local hurt = hp ~= nil and start_health ~= nil and hp < (start_health :: number)
            if not can_emote(ped) or busy(ped) or hurt then
                -- got hit, fell, entered a car, started a fight...
                do_stop(false)
            end
        end
        if sync_emote and #guest_list > 0 then
            watch_guests(ped)
        end
    end
    sync_clock += step
    recruit_t += step
    if recruit_t >= RESCAN_INTERVAL then
        recruit_t = 0
        if ped and sync_emote and (current or sync_on or #guest_list > 0) then
            recruit(ped) -- full-area rescan: newly spawned / arrived / unbusy NPCs join in sync
        end
    end
end)

-- ---------------------------------------------------------------------------
-- HUD
-- ---------------------------------------------------------------------------

local fonts = {}
for _, font in ipairs({ "vi_emotes/fortnite/Fortnite.ttf", "vi_emotes/font.ttf" }) do
    pcall(function()
        fonts.title = vise.ui.load_font(font, 34)
        fonts.label = vise.ui.load_font(font, 22)
        fonts.small = vise.ui.load_font(font, 18)
        fonts.badge = vise.ui.load_font(font, 13)
    end)
    if fonts.title then
        break
    end
end

local function with_font(f, fn)
    local pushed = false
    if f then
        local ok, r = pcall(vise.ui.push_font, f)
        pushed = ok and r == true
    end
    fn()
    if pushed then
        vise.ui.pop_font()
    end
end

local function text_centered(x: number, y: number, s: string, r: number, g: number, b: number, a: number)
    -- PengVIn: the host centres the line itself
    local _, h = vise.ui.measure_text(s)
    vise.ui.draw_text_centered(x + 1.5, y - h / 2 + 1.5, s, 0, 0, 0, a * 0.7)
    vise.ui.draw_text_centered(x, y - h / 2, s, r, g, b, a)
end

-- splits a label into at most two lines that fit max_w
local function wrap2(s: string, max_w: number): { string }
    local w = vise.ui.measure_text(s)
    if w <= max_w then
        return { s }
    end
    local words = string.split(s, " ")
    local best = { s }
    for cut = 1, #words - 1 do
        local a = table.concat(words, " ", 1, cut)
        local b = table.concat(words, " ", cut + 1)
        local wa = vise.ui.measure_text(a)
        local wb = vise.ui.measure_text(b)
        if wa <= max_w and wb <= max_w then
            return { a, b }
        end
        best = { a, b }
    end
    return best
end

-- The RDR2 mod's wheel: 512 px images, hub radius ~100, icons on the ring at radius 178.
local function draw_wheel(vw: number, vh: number)
    local size = math.min(vw, vh) * 0.62
    local scale = size / 512
    local cx, cy = vw / 2, vh / 2
    local x0, y0 = cx - size / 2, cy - size / 2
    local page = pages[ui.page]

    -- PengVIn: no dimming of the whole screen, which its overlay would repaint every frame
    if not vise.ui.draw_image(RDR_DIR .. "wheel_bg.png", x0, y0, size, size, 1, 1, 1, 0.96) then
        vise.ui.draw_rect(x0, y0, size, size, 0.15, 0.16, 0.24, 0.92, size / 2)
    end
    if ui.slot then
        vise.ui.draw_image(RDR_DIR .. `wheel_sel{ui.slot - 1}.png`, x0, y0, size, size, 1, 1, 1, 1)
    end

    local icon = 104 * scale
    local ring = 178 * scale
    if page then
        for i = 1, SLOTS do
            local emote = page.emotes[i]
            if emote then
                local a = (i - 1) * (2 * math.pi / SLOTS)
                local x = cx + math.sin(a) * ring
                local y = cy - math.cos(a) * ring
                local sel = ui.slot == i
                local s = if sel then icon * 1.12 else icon
                local alpha = if sel then 1 else 0.72
                local drawn = emote.icon ~= nil and vise.ui.draw_image(emote.icon, x - s / 2, y - s / 2, s, s, 1, 1, 1, alpha)
                if not drawn then
                    with_font(fonts.small, function()
                        local lines = wrap2(string.upper(emote.label), 120 * scale)
                        local _, lh = vise.ui.measure_text("A")
                        for k, line in ipairs(lines) do
                            text_centered(x, y + (k - (#lines + 1) / 2) * lh * 1.05, line, 1, 1, 1, alpha)
                        end
                    end)
                end
                if emote.walk then
                    with_font(fonts.small, function()
                        text_centered(x + s * 0.42, y + s * 0.40, "W", 1, 0.85, 0.3, alpha)
                    end)
                end
                if emote.is_experimental then
                    with_font(fonts.badge or fonts.small, function()
                        local bw, bh = vise.ui.measure_text("EXP")
                        local pw, ph = bw + 10 * scale, bh + 4 * scale
                        local bx = x
                        local by = y - s * 0.46
                        vise.ui.draw_rect(bx - pw / 2, by - ph / 2, pw, ph, 1.0, 0.45, 0.14, alpha * 0.96, 4 * scale)
                        vise.ui.draw_text(bx - bw / 2, by - bh / 2, "EXP", 0.06, 0.07, 0.12, alpha)
                    end)
                elseif emote.is_new then
                    with_font(fonts.badge or fonts.small, function()
                        local bw, bh = vise.ui.measure_text("NEW")
                        local pw, ph = bw + 10 * scale, bh + 4 * scale
                        local bx = x
                        local by = y - s * 0.46
                        vise.ui.draw_rect(bx - pw / 2, by - ph / 2, pw, ph, 1.0, 0.84, 0.12, alpha * 0.96, 4 * scale)
                        vise.ui.draw_text(bx - bw / 2, by - bh / 2, "NEW", 0.06, 0.07, 0.12, alpha)
                    end)
                end
            end
        end
    end

    -- the hub: the emote's name over the dotted line, the page under it
    local sel_emote = if page and ui.slot then page.emotes[ui.slot] else nil
    local name = if sel_emote then string.upper(sel_emote.label) else ""
    with_font(fonts.title, function()
        local lines = wrap2(name, 170 * scale)
        local _, lh = vise.ui.measure_text("A")
        for k, line in ipairs(lines) do
            text_centered(cx, cy - 14 * scale - (#lines - k) * lh, line, 1, 1, 1, 1)
        end
    end)
    with_font(fonts.small, function()
        if sel_emote and sel_emote.is_experimental then
            text_centered(cx, cy + 12 * scale, "EXPERIMENTAL PROP", 1.0, 0.56, 0.22, 0.98)
            local title = if page then page.title else "-"
            text_centered(cx, cy + 32 * scale, `{title}  {ui.page}/{#pages}`, 0.75, 0.78, 0.9, 0.95)
        else
            local title = if page then page.title else "-"
            text_centered(cx, cy + 24 * scale, `{title}  {ui.page}/{#pages}`, 0.75, 0.78, 0.9, 0.95)
        end
    end)

    -- hints under the wheel
    with_font(fonts.small, function()
        local page_pad = if settings.pad_page_mode == "BUMPERS" then "L1-R1" else "L2-R2"
        text_centered(cx, y0 + size + 22,
            `1-8 / RIGHT STICK  SELECT     SCROLL / {page_pad} / , .  PAGE     0 / CIRCLE  CANCEL`,
            0.85, 0.85, 0.9, 0.95)
        text_centered(cx, y0 + size + 44,
            "STOP AND RESET (R / SQUARE)",
            0.95, 0.86, 0.55, 0.95)
    end)
end

-- Pre-warm wheel background, selection wedges, and emote icons in the background (2 per HUD frame
-- at alpha 0) so scrolling across wheel pages never decodes 8 PNGs synchronously on the render thread.
local prewarm_list: { string } = {}
local prewarm_idx = 1
do
    local seen_tex: { [string]: boolean } = {}
    local function push_tex(p: string?)
        if type(p) == "string" and p ~= "" and not seen_tex[p] then
            seen_tex[p] = true
            table.insert(prewarm_list, p)
        end
    end
    push_tex(RDR_DIR .. "wheel_bg.png")
    for i = 0, SLOTS - 1 do
        push_tex(RDR_DIR .. `wheel_sel{i}.png`)
    end
    for _, e in ipairs(rdr_emotes) do
        push_tex(e.icon)
    end
end

vise.ui.on_hud(function()
    local ok, vw, vh = pcall(vise.ui.viewport_size)
    if not ok or not vw or vw <= 0 or vh <= 0 then
        return
    end
    if not ui.wheel_open and prewarm_idx <= #prewarm_list then
        local last = math.min(#prewarm_list, prewarm_idx + 1)
        for i = prewarm_idx, last do
            -- PengVIn: nil until the host has read the picture
            if vise.ui.draw_image(prewarm_list[i], 0, 0, 1, 1, 1, 1, 1, 0) == nil then
                break
            end
            prewarm_idx = i + 1
        end
    end
    if ui.wheel_open then
        draw_wheel(vw, vh)
    end
    with_font(fonts.label, function()
        local lines = {}
        if settings.show_hud then
            if ui.playing then
                local note = if ui.music_on then "   + MUSIC" else ""
                local walk = if ui.walking then "   (WALKING)" else ""
                table.insert(lines, `{string.upper(ui.playing)}{note}{walk}`)
            end
            if ui.sync_count > 0 then
                local hint = if sync_on then `  ({settings.sync_key} to stop)` else ""
                table.insert(lines, `NPC sync: {ui.sync_count} dancing{hint}`)
            end
        end
        if ui.toast_t > 0 and ui.toast ~= "" then
            table.insert(lines, ui.toast)
        end
        local y = vh * 0.80
        for _, s in ipairs(lines) do
            local w, h = vise.ui.measure_text(s)
            vise.ui.draw_rect(vw / 2 - w / 2 - 14, y - 5, w + 28, h + 10, 0.03, 0.05, 0.14, 0.75, 6)
            vise.ui.draw_rect(vw / 2 - w / 2 - 14, y - 5, 4, h + 10, 0.35, 0.75, 1, 1, 2)
            vise.ui.draw_text(vw / 2 - w / 2, y, s, 1, 1, 1, 1)
            y += h + 14
        end
    end)
end)

-- ---------------------------------------------------------------------------
-- Cleanup on reload / removal
-- ---------------------------------------------------------------------------

vise.on_unload(function(reason: string)
    if reason == "shutdown" then
        return
    end
    set_pause_state(false)
    prop_stop_all()
    music_stop()
    pose_stop(nil)
    if ui.wheel_open then
        pcall(vise.events.emit, "vi_emotes:pose", { cmd = "wheel", open = "0" })
        if settings.slow_wheel then
            time_scale(1.0)
        end
    end
    local ped = player_ped()
    if ped and current then
        if current_posed then
            set_ik_enabled(ped, true)
            set_player_anim_lock(ped, false)
        end
        if walking or walk_mbr ~= nil then
            clear_walk(ped)
        end
        if not current_posed then
            clear_tasks(ped, false)
        end
    end
    for _, h in ipairs(guest_list) do
        release_guest(h)
    end
end)

vise.log(TAG .. `ready: hold {settings.wheel_key} (or {settings.pad_button}) for the emote wheel`)
