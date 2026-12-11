// ---------------------------------------------------------------------------
// NeoX Python .data PyMethodDef ray-redirect implementation
// ---------------------------------------------------------------------------

// Defined with the entry-point helpers further down; the hook state machine
// writes its transitions there so a live session can be read back afterwards.
void WriteStatusLog(const char* fmt, ...);

struct SilentSharedData {
    uint64_t origS2w;        // +0x00  camera.screen_to_world
    uint64_t origHbr;        // +0x08  scene_col.hit_by_ray
    uint64_t origSwp;        // +0x10  scene_col.sweep_test
    uint64_t origMhbr;       // +0x18  world.model.hit_by_ray
    uint64_t origMray;       // +0x20  world.scene.hit_models_by_ray
    uint64_t origMrayEx;     // +0x28  world.scene.hit_models_by_ray_ex
    uint64_t origPick;       // +0x30  world.scene.pick_ray
    uint64_t hookPage;       // +0x38  this page's base; identifies a orphaned stub set
    uint32_t patchedMask;    // +0x40  cleared only by the game restart (informational)
    uint32_t reserved0;      // +0x44
    uint64_t vecType;        // +0x48  math3d.vector PyTypeObject*
    uint64_t reserved1;      // +0x50

    // Frame update block (+0x58 .. +0x83, 44 bytes)
    uint32_t armed;          // +0x58
    uint32_t enableRayHook;  // +0x5C
    float    target[3];      // +0x60
    float    minDotS2w;      // +0x6C
    float    camFwd[3];      // +0x70
    float    minDotHbr;      // +0x7C
    float    minRayLenSq;    // +0x80

    float    epsSq;          // +0x84
    uint64_t magic;          // +0x88

    // Telemetry block (+0x90 .. +0xFF, 112 bytes)
    uint32_t s2wCalls;       // +0x90
    uint32_t s2wRedirs;      // +0x94
    uint32_t hbrCalls;       // +0x98
    uint32_t hbrRedirs;      // +0x9C
    uint32_t hbrShortSkip;   // +0xA0
    uint32_t hbrDotSkip;     // +0xA4
    uint32_t swpCalls;       // +0xA8
    uint32_t swpRedirs;      // +0xAC
    uint32_t mhbrCalls;      // +0xB0
    uint32_t mhbrRedirs;     // +0xB4
    uint32_t mrayCalls;      // +0xB8
    uint32_t mrayRedirs;     // +0xBC
    uint32_t mrayExCalls;    // +0xC0
    uint32_t mrayExRedirs;   // +0xC4
    uint32_t pickCalls;      // +0xC8
    uint32_t pickRedirs;     // +0xCC
    float    lastS2wP0[3];   // +0xD0
    float    lastS2wDir[3];  // +0xDC
    float    lastHbrStart[3];// +0xE8
    float    lastHbrLen;     // +0xF4
};

static_assert(offsetof(SilentSharedData, hookPage) == 0x38, "");
static_assert(offsetof(SilentSharedData, patchedMask) == 0x40, "");
static_assert(offsetof(SilentSharedData, vecType) == 0x48, "");
static_assert(offsetof(SilentSharedData, armed) == 0x58, "");
static_assert(offsetof(SilentSharedData, minRayLenSq) == 0x80, "");
static_assert(offsetof(SilentSharedData, epsSq) == 0x84, "");
static_assert(offsetof(SilentSharedData, magic) == 0x88, "");
static_assert(offsetof(SilentSharedData, s2wCalls) == 0x90, "");
static_assert(offsetof(SilentSharedData, lastHbrLen) == 0xF4, "");

struct SilentFrameUpdate {
    uint32_t armed;
    uint32_t enableRayHook;
    float    target[3];
    float    minDotS2w;
    float    camFwd[3];
    float    minDotHbr;
    float    minRayLenSq;
};
static_assert(sizeof(SilentFrameUpdate) == 0x2C, "");

struct SilentTelemetry {
    uint32_t s2wCalls;
    uint32_t s2wRedirs;
    uint32_t hbrCalls;
    uint32_t hbrRedirs;
    uint32_t hbrShortSkip;
    uint32_t hbrDotSkip;
    uint32_t swpCalls;
    uint32_t swpRedirs;
    uint32_t mhbrCalls;
    uint32_t mhbrRedirs;
    uint32_t mrayCalls;
    uint32_t mrayRedirs;
    uint32_t mrayExCalls;
    uint32_t mrayExRedirs;
    uint32_t pickCalls;
    uint32_t pickRedirs;
    float    lastS2wP0[3];
    float    lastS2wDir[3];
    float    lastHbrStart[3];
    float    lastHbrLen;
};
static_assert(sizeof(SilentTelemetry) == 0x68, "");

// Stubs are emitted back to back from a known start offset and their real
// offsets are recorded as they are placed. Fixed slots meant a slot one byte
// too small silently emitted a truncated stub - unreadable as machine code,
// invisible at compile time. Sequential emission with a returned cursor makes
// an overflow a hard failure at install instead.
constexpr size_t   kSilentStubStartOff = 0x0100;
constexpr size_t   kSilentPageSize    = 0x1000;
// The first stub lands at kSilentStubStartOff; a header that grew past it
// would be overwritten by machine code at install time.
static_assert(sizeof(SilentSharedData) <= kSilentStubStartOff, "");
constexpr uint64_t kSilentPageMagic   = 0x524F5353494C454EULL;

struct SilentStubMap {
    uint32_t s2w = 0;
    uint32_t hbr = 0;
    uint32_t swp = 0;
    uint32_t mhbr = 0;
    uint32_t mray = 0;
    uint32_t mrayEx = 0;
    uint32_t pick = 0;
    uint32_t end = 0;
    bool     ok = false;
};

struct SilentX64Emit {
    uint8_t* base = nullptr;
    size_t   pos = 0;
    size_t   limit = 0;

    void u8(uint8_t b)
    {
        if (pos < limit)
            base[pos++] = b;
    }
    void i32(int32_t v)
    {
        if (pos + 4 <= limit) {
            std::memcpy(base + pos, &v, 4);
            pos += 4;
        }
    }
    void bytes(std::initializer_list<uint8_t> bs)
    {
        for (uint8_t b : bs)
            u8(b);
    }
    void modrmDisp(uint8_t regField, uint8_t baseReg, uint32_t disp)
    {
        if (disp < 0x80) {
            u8(static_cast<uint8_t>(0x40 | ((regField & 7) << 3) | (baseReg & 7)));
            u8(static_cast<uint8_t>(disp));
        } else {
            u8(static_cast<uint8_t>(0x80 | ((regField & 7) << 3) | (baseReg & 7)));
            i32(static_cast<int32_t>(disp));
        }
    }
    void leaR10Page0()
    {
        const int32_t disp = -static_cast<int32_t>(pos + 7);
        bytes({ 0x4C, 0x8D, 0x15 });
        i32(disp);
    }
    void lockIncR10(uint32_t off)
    {
        bytes({ 0xF0, 0x41, 0xFF });
        modrmDisp(0, 10, off);
    }
    void cmpDwordR10Zero(uint32_t off)
    {
        bytes({ 0x41, 0x83 });
        modrmDisp(7, 10, off);
        u8(0x00);
    }
    void callR10(uint32_t off)
    {
        bytes({ 0x41, 0xFF });
        modrmDisp(2, 10, off);
    }
    void jmpR10(uint32_t off)
    {
        bytes({ 0x41, 0xFF });
        modrmDisp(4, 10, off);
    }
    void movR64FromR10(uint8_t dstReg, uint32_t off)
    {
        const uint8_t rex = static_cast<uint8_t>(0x49 | ((dstReg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x8B });
        modrmDisp(dstReg, 10, off);
    }
    void jcc(uint8_t cc, std::vector<size_t>& list)
    {
        bytes({ 0x0F, cc });
        list.push_back(pos);
        i32(0);
    }
    void jmp(std::vector<size_t>& list)
    {
        u8(0xE9);
        list.push_back(pos);
        i32(0);
    }
    void cmpR64MemR10(uint8_t reg, uint32_t off)
    {
        const uint8_t rex = static_cast<uint8_t>(0x49 | ((reg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x3B });
        modrmDisp(reg, 10, off);
    }
    void movMemR10FromR64(uint32_t off, uint8_t reg)
    {
        const uint8_t rex = static_cast<uint8_t>(0x49 | ((reg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x89 });
        modrmDisp(reg, 10, off);
    }
    void movMemR10FromR32(uint32_t off, uint8_t reg)
    {
        const uint8_t rex = static_cast<uint8_t>(0x41 | ((reg >= 8) ? 0x04 : 0x00));
        bytes({ rex, 0x89 });
        modrmDisp(reg, 10, off);
    }
    void movMemR10Imm32(uint32_t off, uint32_t imm)
    {
        bytes({ 0x41, 0xC7 });
        modrmDisp(0, 10, off);
        i32(static_cast<int32_t>(imm));
    }
    void movR64FromReg(uint8_t dstReg, uint8_t baseReg, uint32_t disp)
    {
        const uint8_t rex = static_cast<uint8_t>(
            0x48 | ((dstReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
        bytes({ rex, 0x8B });
        modrmDisp(dstReg, baseReg, disp);
    }
    void movR32FromReg(uint8_t dstReg, uint8_t baseReg, uint32_t disp)
    {
        if (dstReg >= 8 || baseReg >= 8) {
            const uint8_t rex = static_cast<uint8_t>(
                0x40 | ((dstReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
            u8(rex);
        }
        u8(0x8B);
        modrmDisp(dstReg, baseReg, disp);
    }
    void movRegFromR32(uint8_t baseReg, uint32_t disp, uint8_t srcReg)
    {
        if (srcReg >= 8 || baseReg >= 8) {
            const uint8_t rex = static_cast<uint8_t>(
                0x40 | ((srcReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
            u8(rex);
        }
        u8(0x89);
        modrmDisp(srcReg, baseReg, disp);
    }
    void movRegFromR64(uint8_t baseReg, uint32_t disp, uint8_t srcReg)
    {
        const uint8_t rex = static_cast<uint8_t>(
            0x48 | ((srcReg >= 8) ? 0x04 : 0x00) | ((baseReg >= 8) ? 0x01 : 0x00));
        bytes({ rex, 0x89 });
        modrmDisp(srcReg, baseReg, disp);
    }
    void movzxEaxByteReg(uint8_t baseReg, uint32_t disp)
    {
        if (baseReg >= 8)
            u8(0x41);
        bytes({ 0x0F, 0xB6 });
        modrmDisp(0, baseReg, disp);
    }
    void cmpByteRegZero(uint8_t baseReg, uint32_t disp)
    {
        if (baseReg >= 8)
            u8(0x41);
        u8(0x80);
        modrmDisp(7, baseReg, disp);
        u8(0x00);
    }
    void bind(const std::vector<size_t>& list)
    {
        for (size_t f : list) {
            const int32_t rel = static_cast<int32_t>(pos - (f + 4));
            std::memcpy(base + f, &rel, 4);
        }
    }
    void sseMem(uint8_t prefix, uint8_t op2, uint8_t xmm, uint8_t baseReg, uint32_t disp)
    {
        if (prefix) u8(prefix);
        if (baseReg >= 8) u8(0x41);
        bytes({ 0x0F, op2 });
        modrmDisp(xmm, baseReg, disp);
    }
    void movssLoad(uint8_t xmm, uint8_t baseReg, uint32_t disp)  { sseMem(0xF3, 0x10, xmm, baseReg, disp); }
    void movssStore(uint8_t baseReg, uint32_t disp, uint8_t xmm) { sseMem(0xF3, 0x11, xmm, baseReg, disp); }
    void subssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x5C, xmm, baseReg, disp); }
    void minssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x5D, xmm, baseReg, disp); }
    void addssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x58, xmm, baseReg, disp); }
    void mulssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x59, xmm, baseReg, disp); }
    void maxssMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)   { sseMem(0xF3, 0x5F, xmm, baseReg, disp); }
    void comissMem(uint8_t xmm, uint8_t baseReg, uint32_t disp)  { sseMem(0x00, 0x2F, xmm, baseReg, disp); }

    void sseReg(uint8_t prefix, uint8_t op2, uint8_t dst, uint8_t src)
    {
        if (prefix) u8(prefix);
        bytes({ 0x0F, op2, static_cast<uint8_t>(0xC0 | ((dst & 7) << 3) | (src & 7)) });
    }
    void movaps(uint8_t d, uint8_t s) { sseReg(0x00, 0x28, d, s); }
    void xorps(uint8_t d, uint8_t s)  { sseReg(0x00, 0x57, d, s); }
    void subss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x5C, d, s); }
    void minss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x5D, d, s); }
    void maxss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x5F, d, s); }
    void mulss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x59, d, s); }
    void addss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x58, d, s); }
    void divss(uint8_t d, uint8_t s)  { sseReg(0xF3, 0x5E, d, s); }
    void sqrtss(uint8_t d, uint8_t s) { sseReg(0xF3, 0x51, d, s); }
    void comiss(uint8_t d, uint8_t s) { sseReg(0x00, 0x2F, d, s); }
};

size_t EmitRayArgStub(uint8_t* page, size_t startOff, size_t limitOff,
                      uint32_t origFnOff, uint32_t callCntOff, uint32_t redirCntOff,
                      uint8_t minTupleSize, uint8_t arg0TupleOff, uint8_t arg1TupleOff,
                      bool isDirArg, bool logHbrDiag)
{
    SilentX64Emit e{ page, startOff, limitOff };
    std::vector<size_t> callOrigJumps;
    std::vector<size_t> shortJumps;
    std::vector<size_t> dotJumps;
    std::vector<size_t> doneJumps;

    e.u8(0x53);                                          // push rbx
    e.bytes({ 0x48, 0x83, 0xEC, 0x30 });                 // sub rsp, 0x30
    e.bytes({ 0x31, 0xDB });                             // xor ebx, ebx
    e.leaR10Page0();
    e.lockIncR10(callCntOff);
    e.cmpDwordR10Zero(offsetof(SilentSharedData, armed));
    e.jcc(0x84, callOrigJumps);
    e.cmpDwordR10Zero(offsetof(SilentSharedData, enableRayHook));
    e.jcc(0x84, callOrigJumps);
    e.bytes({ 0x48, 0x85, 0xD2 });                       // test rdx, rdx
    e.jcc(0x84, callOrigJumps);
    e.bytes({ 0x48, 0x83, 0x7A, 0x10, minTupleSize });   // cmp qword [rdx+0x10], minTupleSize
    e.jcc(0x82, callOrigJumps);
    e.bytes({ 0x4C, 0x8B, 0x42, arg0TupleOff });         // mov r8, [rdx+arg0]
    e.bytes({ 0x4C, 0x8B, 0x4A, arg1TupleOff });         // mov r9, [rdx+arg1]
    e.bytes({ 0x4D, 0x85, 0xC0 });                       // test r8, r8
    e.jcc(0x84, callOrigJumps);
    e.bytes({ 0x4D, 0x85, 0xC9 });                       // test r9, r9
    e.jcc(0x84, callOrigJumps);
    e.movR64FromR10(11, offsetof(SilentSharedData, vecType));
    e.bytes({ 0x4D, 0x39, 0x58, 0x08 });                 // cmp [r8+0x08], r11
    e.jcc(0x85, callOrigJumps);
    e.bytes({ 0x4D, 0x39, 0x59, 0x08 });                 // cmp [r9+0x08], r11
    e.jcc(0x85, callOrigJumps);

    e.movssLoad(0, 9, 0x10);
    e.movssLoad(1, 9, 0x14);
    e.movssLoad(2, 9, 0x18);
    if (!isDirArg) {
        e.subssMem(0, 8, 0x10);
        e.subssMem(1, 8, 0x14);
        e.subssMem(2, 8, 0x18);
    }
    e.movaps(3, 0); e.mulss(3, 3);
    e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
    e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
    e.comissMem(3, 10, offsetof(SilentSharedData, minRayLenSq));
    if (logHbrDiag) {
        e.jcc(0x82, shortJumps);
        e.jcc(0x8A, callOrigJumps);
    } else {
        e.jcc(0x82, callOrigJumps);
        e.jcc(0x8A, callOrigJumps);
    }
    e.sqrtss(4, 3);

    e.mulssMem(0, 10, offsetof(SilentSharedData, camFwd) + 0);
    e.mulssMem(1, 10, offsetof(SilentSharedData, camFwd) + 4);
    e.mulssMem(2, 10, offsetof(SilentSharedData, camFwd) + 8);
    e.addss(0, 1); e.addss(0, 2);
    e.movssLoad(1, 10, offsetof(SilentSharedData, minDotHbr));
    e.mulss(1, 4);
    e.comiss(0, 1);
    if (logHbrDiag) {
        e.jcc(0x82, dotJumps);
        e.jcc(0x8A, callOrigJumps);
    } else {
        e.jcc(0x82, callOrigJumps);
        e.jcc(0x8A, callOrigJumps);
    }

    if (logHbrDiag) {
        e.movssLoad(0, 8, 0x10); e.movssStore(10, offsetof(SilentSharedData, lastHbrStart) + 0, 0);
        e.movssLoad(0, 8, 0x14); e.movssStore(10, offsetof(SilentSharedData, lastHbrStart) + 4, 0);
        e.movssLoad(0, 8, 0x18); e.movssStore(10, offsetof(SilentSharedData, lastHbrStart) + 8, 0);
        e.movssStore(10, offsetof(SilentSharedData, lastHbrLen), 4);
    }

    e.movssLoad(0, 10, offsetof(SilentSharedData, target) + 0); e.subssMem(0, 8, 0x10);
    e.movssLoad(1, 10, offsetof(SilentSharedData, target) + 4); e.subssMem(1, 8, 0x14);
    e.movssLoad(2, 10, offsetof(SilentSharedData, target) + 8); e.subssMem(2, 8, 0x18);
    e.movaps(3, 0); e.mulss(3, 3);
    e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
    e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
    e.comissMem(3, 10, offsetof(SilentSharedData, epsSq));
    e.jcc(0x86, callOrigJumps);
    e.jcc(0x8A, callOrigJumps);
    e.sqrtss(3, 3);
    e.divss(4, 3);

    e.mulss(0, 4);
    e.mulss(1, 4);
    e.mulss(2, 4);
    if (!isDirArg) {
        e.addssMem(0, 8, 0x10);
        e.addssMem(1, 8, 0x14);
        e.addssMem(2, 8, 0x18);
    }

    e.bytes({ 0x41, 0x8B, 0x41, 0x10, 0x89, 0x44, 0x24, 0x20 });
    e.bytes({ 0x41, 0x8B, 0x41, 0x14, 0x89, 0x44, 0x24, 0x24 });
    e.bytes({ 0x41, 0x8B, 0x41, 0x18, 0x89, 0x44, 0x24, 0x28 });

    e.movssStore(9, 0x10, 0);
    e.movssStore(9, 0x14, 1);
    e.movssStore(9, 0x18, 2);
    e.bytes({ 0x4C, 0x89, 0xCB });                       // mov rbx, r9
    e.lockIncR10(redirCntOff);

    if (logHbrDiag) {
        e.bytes({ 0xEB, 0x00 });
        const size_t jmpPos = e.pos - 1;
        e.bind(shortJumps);
        e.lockIncR10(offsetof(SilentSharedData, hbrShortSkip));
        const size_t jmpShortPos = e.pos;
        e.bytes({ 0xEB, 0x00 });
        e.bind(dotJumps);
        e.lockIncR10(offsetof(SilentSharedData, hbrDotSkip));
        page[jmpPos] = static_cast<uint8_t>(e.pos - (jmpPos + 1));
        page[jmpShortPos + 1] = static_cast<uint8_t>(e.pos - (jmpShortPos + 2));
    }

    e.bind(callOrigJumps);
    e.callR10(origFnOff);
    e.bytes({ 0x48, 0x85, 0xDB });                       // test rbx, rbx
    e.jcc(0x84, doneJumps);
    e.bytes({ 0x44, 0x8B, 0x44, 0x24, 0x20, 0x44, 0x89, 0x43, 0x10 });
    e.bytes({ 0x44, 0x8B, 0x44, 0x24, 0x24, 0x44, 0x89, 0x43, 0x14 });
    e.bytes({ 0x44, 0x8B, 0x44, 0x24, 0x28, 0x44, 0x89, 0x43, 0x18 });

    e.bind(doneJumps);
    e.bytes({ 0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3 });     // add rsp, 0x30; pop rbx; ret
    return e.pos;
}

SilentStubMap EmitSilentStubs(uint8_t* page, size_t pageSize)
{
    SilentStubMap m{};
    size_t cursor = kSilentStubStartOff;

    // Stub 0: camera.screen_to_world(self [rcx], args [rdx]).
    // Return value is the (p0, dir) tuple. The stub calls the engine first so
    // p0 and the tuple lifetime are real, then only rewrites dir when the
    // engine's own direction is within the cone of the camera forward - that
    // gate is what keeps the redirect off every ray the game casts for
    // anything other than the local view.
    {
        m.s2w = static_cast<uint32_t>(cursor);
        SilentX64Emit e{ page, cursor, pageSize };
        std::vector<size_t> doneJumps;

        e.bytes({ 0x48, 0x83, 0xEC, 0x28 });
        e.leaR10Page0();
        e.lockIncR10(offsetof(SilentSharedData, s2wCalls));
        e.callR10(offsetof(SilentSharedData, origS2w));
        e.leaR10Page0();
        e.bytes({ 0x48, 0x85, 0xC0 });                   // test rax, rax
        e.jcc(0x84, doneJumps);
        e.cmpDwordR10Zero(offsetof(SilentSharedData, armed));
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x83, 0x78, 0x10, 0x02 });       // cmp qword [rax+0x10], 2
        e.jcc(0x82, doneJumps);
        e.bytes({ 0x48, 0x8B, 0x48, 0x18 });             // mov rcx, [rax+0x18]
        e.bytes({ 0x48, 0x8B, 0x50, 0x20 });             // mov rdx, [rax+0x20]
        e.bytes({ 0x48, 0x85, 0xC9 });
        e.jcc(0x84, doneJumps);
        e.bytes({ 0x48, 0x85, 0xD2 });
        e.jcc(0x84, doneJumps);
        e.movR64FromR10(8, offsetof(SilentSharedData, vecType));
        e.bytes({ 0x4C, 0x39, 0x41, 0x08 });             // cmp [rcx+0x08], r8
        e.jcc(0x85, doneJumps);
        e.bytes({ 0x4C, 0x39, 0x42, 0x08 });             // cmp [rdx+0x08], r8
        e.jcc(0x85, doneJumps);

        e.movssLoad(0, 2, 0x10);
        e.movssLoad(1, 2, 0x14);
        e.movssLoad(2, 2, 0x18);
        e.movaps(3, 0); e.mulss(3, 3);
        e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
        e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
        e.comissMem(3, 10, offsetof(SilentSharedData, epsSq));
        e.jcc(0x86, doneJumps);                          // je  (zero direction)
        e.jcc(0x8A, doneJumps);                          // jp  (NaN)
        e.sqrtss(4, 3);

        e.movssStore(10, offsetof(SilentSharedData, lastS2wDir) + 0, 0);
        e.movssStore(10, offsetof(SilentSharedData, lastS2wDir) + 4, 1);
        e.movssStore(10, offsetof(SilentSharedData, lastS2wDir) + 8, 2);
        e.movssLoad(5, 1, 0x10); e.movssStore(10, offsetof(SilentSharedData, lastS2wP0) + 0, 5);
        e.movssLoad(5, 1, 0x14); e.movssStore(10, offsetof(SilentSharedData, lastS2wP0) + 4, 5);
        e.movssLoad(5, 1, 0x18); e.movssStore(10, offsetof(SilentSharedData, lastS2wP0) + 8, 5);

        e.mulssMem(0, 10, offsetof(SilentSharedData, camFwd) + 0);
        e.mulssMem(1, 10, offsetof(SilentSharedData, camFwd) + 4);
        e.mulssMem(2, 10, offsetof(SilentSharedData, camFwd) + 8);
        e.addss(0, 1); e.addss(0, 2);
        e.movssLoad(1, 10, offsetof(SilentSharedData, minDotS2w));
        e.mulss(1, 4);
        e.comiss(0, 1);
        e.jcc(0x82, doneJumps);                          // dot < min*len
        e.jcc(0x8A, doneJumps);

        e.movssLoad(0, 10, offsetof(SilentSharedData, target) + 0); e.subssMem(0, 1, 0x10);
        e.movssLoad(1, 10, offsetof(SilentSharedData, target) + 4); e.subssMem(1, 1, 0x14);
        e.movssLoad(2, 10, offsetof(SilentSharedData, target) + 8); e.subssMem(2, 1, 0x18);
        e.movaps(3, 0); e.mulss(3, 3);
        e.movaps(5, 1); e.mulss(5, 5); e.addss(3, 5);
        e.movaps(5, 2); e.mulss(5, 5); e.addss(3, 5);
        e.comissMem(3, 10, offsetof(SilentSharedData, epsSq));
        e.jcc(0x86, doneJumps);
        e.jcc(0x8A, doneJumps);
        e.sqrtss(3, 3);
        e.divss(4, 3);

        e.mulss(0, 4); e.movssStore(2, 0x10, 0);
        e.mulss(1, 4); e.movssStore(2, 0x14, 1);
        e.mulss(2, 4); e.movssStore(2, 0x18, 2);
        e.lockIncR10(offsetof(SilentSharedData, s2wRedirs));

        e.bind(doneJumps);
        e.bytes({ 0x48, 0x83, 0xC4, 0x28, 0xC3 });       // add rsp, 0x28; ret
        cursor = e.pos;
    }

    // Every remaining stub shares one body: validate the two math3d.vector
    // arguments, gate on length and on the angle between the ray and the
    // camera forward, then rebuild the endpoint along the camera-to-target
    // line and hand it to the original function. The original result object
    // owns the collision record; the stub restores the caller's endpoint into
    // the argument tuples afterwards so the engine keeps its own state.
    {
        m.hbr = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origHbr),
                                offsetof(SilentSharedData, hbrCalls),
                                offsetof(SilentSharedData, hbrRedirs),
                                2, 0x18, 0x20, false, true);

        m.swp = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origSwp),
                                offsetof(SilentSharedData, swpCalls),
                                offsetof(SilentSharedData, swpRedirs),
                                3, 0x20, 0x28, false, false);

        m.mhbr = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origMhbr),
                                offsetof(SilentSharedData, mhbrCalls),
                                offsetof(SilentSharedData, mhbrRedirs),
                                2, 0x18, 0x20, true, false);

        m.mray = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origMray),
                                offsetof(SilentSharedData, mrayCalls),
                                offsetof(SilentSharedData, mrayRedirs),
                                2, 0x18, 0x20, true, false);

        m.mrayEx = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origMrayEx),
                                offsetof(SilentSharedData, mrayExCalls),
                                offsetof(SilentSharedData, mrayExRedirs),
                                2, 0x18, 0x20, true, false);

        m.pick = static_cast<uint32_t>(cursor);
        cursor = EmitRayArgStub(page, cursor, pageSize,
                                offsetof(SilentSharedData, origPick),
                                offsetof(SilentSharedData, pickCalls),
                                offsetof(SilentSharedData, pickRedirs),
                                2, 0x18, 0x20, true, false);
    }

    m.end = static_cast<uint32_t>(cursor);
    m.ok  = (cursor < pageSize) && (m.end > m.pick) && (m.s2w == kSilentStubStartOff);
    return m;
}

struct SilentHookState {
    bool        installed = false;
    uint32_t    patchedMask = 0;
    uint64_t    remotePage = 0;
    uint64_t    boundBase = 0;
    ULONGLONG   lastRetryMs = 0;
    ULONGLONG   lastVerifyMs = 0;
    uint32_t    rngState = 0x9E3779B9u;
    bool        shotRollPass = true;
    ULONGLONG   lastRollMs = 0;
    ULONGLONG   lastDiagMs = 0;
    bool        prevArmed = false;
    uint32_t    mirroredMask = 0;
    uint32_t    lastS2wCalls = 0;
    SilentStubMap stubs{};
};

SilentHookState g_silentHook{};

bool SilentWriteRaw(uint64_t va, const void* src, size_t len)
{
    if (!g_proc || !g_writeOk || !va)
        return false;
    SIZE_T put = 0;
    if (!WriteProcessMemory(g_proc, reinterpret_cast<LPVOID>(va), src, len, &put))
        return false;
    return put == len;
}

uint32_t SilentNextRand(uint32_t& state)
{
    uint32_t x = state ? state : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

void ResetSilentAimTrack();

void ResetSilentTelemetry()
{
    ResetSilentAimTrack();
    g_silentAimSrc = 0;
    g_silentAimLeadM = 0.0f;
    g_silentLockedValid = false;
    g_silentArmed = false;
    g_silentLockedId = 0;
    g_silentLockedPos[0] = g_silentLockedPos[1] = g_silentLockedPos[2] = 0.0f;
    g_silentLockedConeDeg = 0.0f;
    g_silentLockedDistM = 0.0f;
    g_silentS2wCalls = 0;
    g_silentS2wRedirs = 0;
    g_silentHbrCalls = 0;
    g_silentHbrRedirs = 0;
    g_silentHbrShortSkip = 0;
    g_silentHbrDotSkip = 0;
    g_silentSwpCalls = 0;
    g_silentSwpRedirs = 0;
    g_silentMhbrCalls = 0;
    g_silentMhbrRedirs = 0;
    g_silentMrayCalls = 0;
    g_silentMrayRedirs = 0;
    g_silentMrayExCalls = 0;
    g_silentMrayExRedirs = 0;
    g_silentPickCalls = 0;
    g_silentPickRedirs = 0;
    g_silentLastS2wP0[0] = g_silentLastS2wP0[1] = g_silentLastS2wP0[2] = 0.0f;
    g_silentLastS2wDir[0] = g_silentLastS2wDir[1] = g_silentLastS2wDir[2] = 0.0f;
    g_silentLastHbrStart[0] = g_silentLastHbrStart[1] = g_silentLastHbrStart[2] = 0.0f;
    g_silentLastHbrLen = 0.0f;
}

// Every slot the redirect can own, in the order the emitter lays the stubs
// down. `rva` is the PyMethodDef function cell, `bit` its patch bit, and the
// original RVAs run parallel so a restore never has to guess where a slot
// pointed before we touched it.
struct SilentSlotDesc {
    uint32_t    rva;
    uint32_t    bit;
    const char* name;
};

SilentSlotDesc kSilentSlots[] = {
    { static_cast<uint32_t>(kRvaScreenToWorldMeth), kSilentSlotS2w,    "s2w"    },
    { static_cast<uint32_t>(kRvaHitByRayMeth),      kSilentSlotHbr,    "hbr"    },
    { static_cast<uint32_t>(kRvaSweepTestMeth),     kSilentSlotSwp,    "swp"    },
    { static_cast<uint32_t>(kRvaModelHitByRayMeth), kSilentSlotMhbr,   "mhbr"   },
    { static_cast<uint32_t>(kRvaHitModelsMeth),     kSilentSlotMray,   "mray"   },
    { static_cast<uint32_t>(kRvaHitModelsExMeth),   kSilentSlotMrayEx, "mrayEx" },
    { static_cast<uint32_t>(kRvaPickRayMeth),       kSilentSlotPick,   "pick"   },
};
constexpr int kSilentSlotCount = static_cast<int>(sizeof(kSilentSlots) / sizeof(kSilentSlots[0]));

uint64_t kSilentOrigRvas[kSilentSlotCount] = {
    kRvaScreenToWorldFn,
    kRvaHitByRayFn,
    kRvaSweepTestFn,
    kRvaModelHitByRayFn,
    kRvaHitModelsFn,
    kRvaHitModelsExFn,
    kRvaPickRayFn,
};

uint32_t SilentStubOffsetForBit(uint32_t bit)
{
    switch (bit) {
    case kSilentSlotS2w:    return g_silentHook.stubs.s2w;
    case kSilentSlotHbr:    return g_silentHook.stubs.hbr;
    case kSilentSlotSwp:    return g_silentHook.stubs.swp;
    case kSilentSlotMhbr:   return g_silentHook.stubs.mhbr;
    case kSilentSlotMray:   return g_silentHook.stubs.mray;
    case kSilentSlotMrayEx: return g_silentHook.stubs.mrayEx;
    case kSilentSlotPick:   return g_silentHook.stubs.pick;
    default:                return 0;
    }
}

int SilentPatchedRayCount()
{
    int n = 0;
    for (uint32_t bit = kSilentSlotHbr; bit <= kSilentSlotPick; bit <<= 1)
        if (g_silentHook.patchedMask & bit)
            ++n;
    return n;
}

void SilentFormatHookedStatus(const char* state)
{
    const int rays = SilentPatchedRayCount();
    if (rays == 0)
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "hooked (s2w) | %s", state);
    else if (rays == 6)
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "hooked (s2w+ray) | %s", state);
    else
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "hooked (s2w+%dray) | %s", rays,
                      state);
}

// A stub page is ours when the header carries the magic AND points at itself.
// The self pointer is what separates a live page from a recycled allocation at
// the same address - a magic alone would survive a free/reuse cycle.
bool SilentPageLooksOurs(uint64_t page)
{
    if (!page)
        return false;
    uint64_t magic = 0;
    uint64_t self = 0;
    return Read(page + offsetof(SilentSharedData, magic), magic) &&
           magic == kSilentPageMagic &&
           Read(page + offsetof(SilentSharedData, hookPage), self) &&
           self == page;
}

// A killed overlay leaves its stubs patched into a page nobody owns any more.
// Disarm the page, restore every slot that points inside it, then free it so
// the fresh install has somewhere to live.
bool SilentRestoreStalePage(uint64_t& pageOut)
{
    pageOut = 0;
    if (!g_base || !g_writeOk)
        return false;

    uint64_t cur = 0;
    if (!Read(g_base + kRvaScreenToWorldMeth, cur))
        return false;
    if (cur == g_base + kRvaScreenToWorldFn)
        return false;

    const uint64_t foundPage = cur & ~0xFFFULL;
    if (!SilentPageLooksOurs(foundPage))
        return false;

    const uint32_t zeros[2] = { 0u, 0u };
    SilentWriteRaw(foundPage + offsetof(SilentSharedData, armed), zeros, sizeof(zeros));

    for (int i = 0; i < kSilentSlotCount; ++i) {
        const uint64_t slotVa = g_base + kSilentSlots[i].rva;
        uint64_t v = 0;
        if (!Read(slotVa, v))
            continue;
        if (v < foundPage || v >= foundPage + kSilentPageSize)
            continue;
        const uint64_t orig = g_base + kSilentOrigRvas[i];
        SilentWriteRaw(slotVa, &orig, sizeof(orig));
    }

    Sleep(25);
    VirtualFreeEx(g_proc, reinterpret_cast<LPVOID>(foundPage), 0, MEM_RELEASE);
    pageOut = foundPage;
    return true;
}

void UninstallSilentHook()
{
    if (!g_silentHook.installed) {
        ResetSilentTelemetry();
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "idle");
        return;
    }

    const bool targetAlive = g_proc && (WaitForSingleObject(g_proc, 0) != WAIT_OBJECT_0);
    if (targetAlive && g_writeOk && g_silentHook.boundBase && g_silentHook.remotePage) {
        const uint32_t zeros[2] = { 0u, 0u };
        SilentWriteRaw(g_silentHook.remotePage + offsetof(SilentSharedData, armed),
                       zeros, sizeof(zeros));

        for (int i = 0; i < kSilentSlotCount; ++i) {
            const uint32_t bit = kSilentSlots[i].bit;
            if (!(g_silentHook.patchedMask & bit))
                continue;
            const uint64_t slotVa = g_silentHook.boundBase + kSilentSlots[i].rva;
            uint64_t cur = 0;
            if (!Read(slotVa, cur))
                continue;

            // Only restore what we still own. A slot the game rewrote after us
            // belongs to the game now, and putting a stale pointer back is how
            // a clean exit turns into a crash on the next cast.
            if (cur != g_silentHook.remotePage + SilentStubOffsetForBit(bit))
                continue;
            const uint64_t orig = g_silentHook.boundBase + kSilentOrigRvas[i];
            SilentWriteRaw(slotVa, &orig, sizeof(orig));
        }

        Sleep(25);
        VirtualFreeEx(g_proc, reinterpret_cast<LPVOID>(g_silentHook.remotePage), 0, MEM_RELEASE);
    }

    g_silentHook.installed = false;
    g_silentHook.patchedMask = 0;
    g_silentHook.mirroredMask = 0;
    g_silentHook.remotePage = 0;
    g_silentHook.boundBase = 0;
    g_silentHook.stubs = SilentStubMap{};
    ResetSilentTelemetry();
    std::snprintf(g_silentStatus, sizeof(g_silentStatus), "idle");
}

// Re-asserts or withdraws the ray stubs against the current method table.
// Returns false only when the screen_to_world slot no longer carries our stub:
// the table was rebuilt and the whole page is dead, which needs a reinstall.
// A single ray slot that drifted is not fatal - it is dropped from the mask and
// retried on the next pass, because the engine rebuilds those cells per match.
bool RefreshSilentRayPatches(bool wantRayHook, bool verbose)
{
    bool s2wAlive = false;

    for (int i = 0; i < kSilentSlotCount; ++i) {
        const SilentSlotDesc& d = kSilentSlots[i];
        const bool isFirst = (d.bit == kSilentSlotS2w);
        const bool wantThis = isFirst || wantRayHook;

        uint64_t cur = 0;
        if (!Read(g_base + d.rva, cur))
            continue;

        const uint64_t orig = g_base + kSilentOrigRvas[i];
        const uint64_t stub = g_silentHook.remotePage + SilentStubOffsetForBit(d.bit);

        if (!wantThis) {
            if (cur == stub) {
                if (SilentWriteRaw(g_base + d.rva, &orig, sizeof(orig))) {
                    g_silentHook.patchedMask &= ~d.bit;
                    if (verbose)
                        WriteStatusLog("silent: withdrew %s stub", d.name);
                }
            } else if (g_silentHook.patchedMask & d.bit) {
                g_silentHook.patchedMask &= ~d.bit;
            }
            continue;
        }

        if (cur == stub) {
            g_silentHook.patchedMask |= d.bit;
            if (isFirst)
                s2wAlive = true;
            continue;
        }

        g_silentHook.patchedMask &= ~d.bit;

        if (cur != orig) {
            if (verbose)
                WriteStatusLog("silent: %s slot drift -> 0x%llX", d.name,
                               static_cast<unsigned long long>(cur));
            continue;
        }

        if (SilentWriteRaw(g_base + d.rva, &stub, sizeof(stub))) {
            g_silentHook.patchedMask |= d.bit;
            if (isFirst)
                s2wAlive = true;
            if (verbose)
                WriteStatusLog("silent: repatched %s", d.name);
        }
    }

    // Keep the page's own copy of the mask in step with the host so a stale
    // page read back after a kill still describes what it had patched.
    if (g_silentHook.remotePage && g_silentHook.mirroredMask != g_silentHook.patchedMask) {
        g_silentHook.mirroredMask = g_silentHook.patchedMask;
        SilentWriteRaw(g_silentHook.remotePage + offsetof(SilentSharedData, patchedMask),
                       &g_silentHook.mirroredMask, sizeof(g_silentHook.mirroredMask));
    }

    return s2wAlive;
}

bool EnsureSilentHookInstalled(bool wantRayHook)
{
    if (!g_proc || !g_base) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "waiting for process");
        return false;
    }
    if (!g_writeOk) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "no write handle (run elevated)");
        return false;
    }

    if (g_silentHook.installed) {
        if (g_silentHook.boundBase != g_base) {
            UninstallSilentHook();
        } else {
            const ULONGLONG t = GetTickCount64();
            const bool full = (t - g_silentHook.lastVerifyMs >= 2000);
            if (full)
                g_silentHook.lastVerifyMs = t;
            if (RefreshSilentRayPatches(wantRayHook, full))
                return true;
            WriteStatusLog("silent: s2w stub lost (table rebuilt) - reinstalling");
            UninstallSilentHook();
            g_silentHook.lastRetryMs = 0;
        }
    }

    const ULONGLONG nowMs = GetTickCount64();
    if (g_silentHook.lastRetryMs && (nowMs - g_silentHook.lastRetryMs) < 1000)
        return false;
    g_silentHook.lastRetryMs = nowMs;

    const uint64_t base = g_base;
    uint64_t curS2w = 0;
    if (!Read(base + kRvaScreenToWorldMeth, curS2w)) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "slot read failed");
        return false;
    }

    if (curS2w != base + kRvaScreenToWorldFn) {
        uint64_t stalePage = 0;
        if (SilentRestoreStalePage(stalePage)) {
            WriteStatusLog("silent: reclaimed orphaned stub page 0x%llX",
                           static_cast<unsigned long long>(stalePage));
            if (!Read(base + kRvaScreenToWorldMeth, curS2w)) {
                std::snprintf(g_silentStatus, sizeof(g_silentStatus), "slot re-read failed");
                return false;
            }
        }
    }

    if (curS2w != base + kRvaScreenToWorldFn) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus),
                      "s2w slot mismatch (+0x%llX)",
                      static_cast<unsigned long long>(curS2w - base));
        return false;
    }

    // Count the ray cells that still carry the shipped function before
    // touching anything. A mismatch here is a game update; the install goes
    // ahead on s2w and simply skips the cells it does not recognise.
    int rayReady = 0;
    for (int i = 1; i < kSilentSlotCount; ++i) {
        uint64_t v = 0;
        if (Read(base + kSilentSlots[i].rva, v) && v == base + kSilentOrigRvas[i])
            ++rayReady;
    }

    void* remote = VirtualAllocEx(g_proc, nullptr, kSilentPageSize,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "alloc failed (%lu)", GetLastError());
        return false;
    }

    uint8_t page[kSilentPageSize];
    std::memset(page, 0xCC, sizeof(page));

    const uint64_t remoteVa = reinterpret_cast<uint64_t>(remote);

    SilentSharedData sh{};
    sh.origS2w       = base + kRvaScreenToWorldFn;
    sh.origHbr       = base + kRvaHitByRayFn;
    sh.origSwp       = base + kRvaSweepTestFn;
    sh.origMhbr      = base + kRvaModelHitByRayFn;
    sh.origMray      = base + kRvaHitModelsFn;
    sh.origMrayEx    = base + kRvaHitModelsExFn;
    sh.origPick      = base + kRvaPickRayFn;
    sh.hookPage      = remoteVa;
    sh.patchedMask   = 0;
    sh.vecType       = base + kRvaMath3dVecType;
    sh.armed         = 0;
    sh.enableRayHook = wantRayHook ? 1u : 0u;
    sh.minDotS2w     = 0.85f;
    sh.camFwd[2]     = 1.0f;

    // Placeholders only: UpdateSilentAim writes the live gates before the
    // first publish, and armed stays 0 until then. Kept in step with the
    // frame-update values so the page never carries a gate the code dropped.
    sh.minDotHbr     = 0.93f;
    sh.minRayLenSq   = 225.0f;
    sh.epsSq         = 1.0e-4f;
    sh.magic         = kSilentPageMagic;
    std::memcpy(page, &sh, sizeof(sh));

    g_silentHook.stubs = EmitSilentStubs(page, sizeof(page));
    if (!g_silentHook.stubs.ok) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "stub overflow (%u/%u)",
                      g_silentHook.stubs.end, static_cast<unsigned>(kSilentPageSize));
        WriteStatusLog("silent: stub emit overflow end=%u page=%u",
                       g_silentHook.stubs.end, static_cast<unsigned>(kSilentPageSize));
        return false;
    }

    if (!SilentWriteRaw(remoteVa, page, sizeof(page))) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "stub write failed");
        return false;
    }
    FlushInstructionCache(g_proc, remote, sizeof(page));

    g_silentHook.remotePage   = remoteVa;
    g_silentHook.boundBase    = base;
    g_silentHook.patchedMask  = 0;
    g_silentHook.mirroredMask = 0;
    g_silentHook.installed    = false;

    const uint64_t stubS2w = remoteVa + g_silentHook.stubs.s2w;
    if (!SilentWriteRaw(base + kRvaScreenToWorldMeth, &stubS2w, sizeof(stubS2w))) {
        VirtualFreeEx(g_proc, remote, 0, MEM_RELEASE);
        g_silentHook.remotePage = 0;
        g_silentHook.boundBase = 0;
        g_silentHook.stubs = SilentStubMap{};
        std::snprintf(g_silentStatus, sizeof(g_silentStatus), "s2w patch failed");
        return false;
    }
    g_silentHook.patchedMask = kSilentSlotS2w;
    g_silentHook.installed   = true;
    g_silentHook.lastVerifyMs = GetTickCount64();
    g_silentHook.lastS2wCalls = 0;

    RefreshSilentRayPatches(wantRayHook, false);

    WriteStatusLog("silent: installed page=0x%llX stubs=0x%X..0x%X mask=0x%X rayReady=%d",
                   static_cast<unsigned long long>(remoteVa),
                   g_silentHook.stubs.s2w, g_silentHook.stubs.end,
                   g_silentHook.patchedMask, rayReady);
    SilentFormatHookedStatus("standby");
    return true;
}

void DisarmSilentAim(const Settings& s)
{
    if (!s.silentAim) {
        g_silentToggled = false;
        UninstallSilentHook();
        return;
    }
    g_silentLockedValid = false;
    g_silentArmed = false;
    g_silentKeyPrev = false;
    if (g_silentHook.installed && g_silentHook.remotePage) {
        const uint32_t zero = 0u;
        SilentWriteRaw(g_silentHook.remotePage + offsetof(SilentSharedData, armed),
                       &zero, sizeof(zero));
        SilentFormatHookedStatus("standby");
    }
}

void ShutdownSilentAim()
{
    UninstallSilentHook();
}
