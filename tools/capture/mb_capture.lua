-- MAME autoboot script that records the Mockingboard's AY register writes as a dual-AY VGM.

local out_path = os.getenv("CAP_OUT")
local slot = tonumber(os.getenv("CAP_SLOT") or "4")
local start_at = tonumber(os.getenv("CAP_START") or "0")
local base = 0xC000 + slot * 0x100

local VGM_RATE = 44100
local AY_CLOCK = 1020484

local ora = { 0, 0 }
local latch = { 0, 0 }
local regs = { {}, {} }
local events = {}
local recording = false
local stats = { writes = { 0, 0 }, resets = { 0, 0 }, high_nibble = 0, other = 0 }

local function now() return manager.machine.time:as_double() end

local function emit(chip, reg, val)
    regs[chip + 1][reg] = val
    if recording then events[#events + 1] = { now(), chip, reg, val } end
end

local function on_write(offset, data)
    local a = offset & 0xFF
    local chip = (a & 0x80) ~= 0 and 1 or 0
    local r = a & 0x7F
    if r == 0x01 or r == 0x0F then
        ora[chip + 1] = data
    elseif r == 0x00 then
        if data & 0x04 == 0 then
            stats.resets[chip + 1] = stats.resets[chip + 1] + 1
            for reg = 0, 13 do emit(chip, reg, 0) end
        elseif data & 0x03 == 0x03 then
            if ora[chip + 1] & 0xF0 ~= 0 then stats.high_nibble = stats.high_nibble + 1 end
            latch[chip + 1] = ora[chip + 1] & 0x0F
        elseif data & 0x03 == 0x02 then
            stats.writes[chip + 1] = stats.writes[chip + 1] + 1
            if latch[chip + 1] <= 13 then emit(chip, latch[chip + 1], ora[chip + 1]) end
        end
    elseif r > 0x0F then
        stats.other = stats.other + 1
    end
end

local space = manager.machine.devices[":maincpu"].spaces["program"]
_G.mb_capture_tap = space:install_write_tap(base, base + 0xFF, "mb_capture", function(offset, data, mask)
    on_write(offset, data)
end)

local function u32(v) return string.pack("<I4", v) end

local function write_vgm()
    local body = {}
    local t0 = start_at
    local pos = 0
    local function wait_to(t)
        local target = math.floor((t - t0) * VGM_RATE + 0.5)
        local gap = target - pos
        while gap > 0 do
            local w = math.min(gap, 65535)
            body[#body + 1] = string.char(0x61) .. string.pack("<I2", w)
            gap = gap - w
        end
        if target > pos then pos = target end
    end
    for _, e in ipairs(events) do
        wait_to(e[1])
        body[#body + 1] = string.char(0xA0, e[3] | (e[2] << 7), e[4])
    end
    wait_to(now())
    body[#body + 1] = string.char(0x66)
    local data = table.concat(body)
    local header = { "Vgm ", u32(0x100 - 4 + #data), u32(0x171), string.rep("\0", 0x0C), u32(pos),
                     string.rep("\0", 0x34 - 0x1C), u32(0x100 - 0x34) }
    local h = table.concat(header)
    h = h .. string.rep("\0", 0x74 - #h) .. u32(AY_CLOCK | 0x40000000) .. string.char(0, 0, 0, 0)
    h = h .. string.rep("\0", 0x100 - #h)
    local f = assert(io.open(out_path, "wb"))
    f:write(h, data)
    f:close()
    print(string.format("mb_capture: %d events, %.1f s, AY writes %d/%d, resets %d/%d, high-nibble latches %d, other-range writes %d",
        #events, pos / VGM_RATE, stats.writes[1], stats.writes[2], stats.resets[1], stats.resets[2],
        stats.high_nibble, stats.other))
end

local keys = {}
for t, text in string.gmatch(os.getenv("CAP_KEYS") or "", "([%d%.]+)=([^;]*)") do
    keys[#keys + 1] = { tonumber(t), (text:gsub("\\r", "\r")) }
end
local snaps = {}
for t in string.gmatch(os.getenv("CAP_SNAPS") or "", "[%d%.]+") do snaps[#snaps + 1] = tonumber(t) end

_G.mb_capture_frame = emu.add_machine_frame_notifier(function()
    local t = now()
    if not recording and t >= start_at then
        recording = true
        for chip = 0, 1 do
            for reg = 0, 13 do
                local v = regs[chip + 1][reg]
                if v then events[#events + 1] = { t, chip, reg, v } end
            end
        end
    end
    while #keys > 0 and t >= keys[1][1] do
        manager.machine.natkeyboard:post(table.remove(keys, 1)[2])
    end
    while #snaps > 0 and t >= snaps[1] do
        table.remove(snaps, 1)
        manager.machine.video:snapshot()
    end
end)

_G.mb_capture_stop = emu.add_machine_stop_notifier(write_vgm)
