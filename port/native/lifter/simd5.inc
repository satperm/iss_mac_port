/* SIMD (VEX/AVX) instructions for lift4.c, lane by lane in C with x86's own rules where they
 * differ from ARM's (min/max operand order, compares with NaN, float->int out of range, ucomiss
 * flags, dpps summation order). Vector registers are c->v[i][0..7] (32-bit lanes of ymm i);
 * VEX.128 writes zero lanes 4..7. Approximations (rcpps, rsqrtps) are not supported: their x86
 * tables are not reproduced yet. Included by lift4.c. */

static int vreg(ZydisRegister r) {
    if (r >= ZYDIS_REGISTER_XMM0 && r <= ZYDIS_REGISTER_XMM15) return (int)(r - ZYDIS_REGISTER_XMM0);
    if (r >= ZYDIS_REGISTER_YMM0 && r <= ZYDIS_REGISTER_YMM15) return (int)(r - ZYDIS_REGISTER_YMM0);
    return -1;
}

static const ZydisMnemonic simd_ok[] = {
    ZYDIS_MNEMONIC_VMOVAPS, ZYDIS_MNEMONIC_VMOVUPS, ZYDIS_MNEMONIC_VMOVDQA, ZYDIS_MNEMONIC_VMOVDQU,
    ZYDIS_MNEMONIC_VMOVAPD, ZYDIS_MNEMONIC_VMOVUPD, ZYDIS_MNEMONIC_VMOVSS, ZYDIS_MNEMONIC_VMOVSD,
    ZYDIS_MNEMONIC_VMOVD, ZYDIS_MNEMONIC_VMOVQ, ZYDIS_MNEMONIC_VADDPS, ZYDIS_MNEMONIC_VSUBPS,
    ZYDIS_MNEMONIC_VMULPS, ZYDIS_MNEMONIC_VDIVPS, ZYDIS_MNEMONIC_VADDSS, ZYDIS_MNEMONIC_VSUBSS,
    ZYDIS_MNEMONIC_VMULSS, ZYDIS_MNEMONIC_VDIVSS, ZYDIS_MNEMONIC_VSQRTPS, ZYDIS_MNEMONIC_VSQRTSS,
    ZYDIS_MNEMONIC_VMAXPS, ZYDIS_MNEMONIC_VMINPS, ZYDIS_MNEMONIC_VMAXSS, ZYDIS_MNEMONIC_VMINSS,
    ZYDIS_MNEMONIC_VXORPS, ZYDIS_MNEMONIC_VANDPS, ZYDIS_MNEMONIC_VANDNPS, ZYDIS_MNEMONIC_VORPS,
    ZYDIS_MNEMONIC_VPXOR, ZYDIS_MNEMONIC_VPAND, ZYDIS_MNEMONIC_VPANDN, ZYDIS_MNEMONIC_VPOR,
    ZYDIS_MNEMONIC_VPSHUFD, ZYDIS_MNEMONIC_VSHUFPS, ZYDIS_MNEMONIC_VUNPCKLPS, ZYDIS_MNEMONIC_VUNPCKHPS,
    ZYDIS_MNEMONIC_VMOVHLPS, ZYDIS_MNEMONIC_VMOVLHPS, ZYDIS_MNEMONIC_VINSERTPS, ZYDIS_MNEMONIC_VBLENDPS,
    ZYDIS_MNEMONIC_VBLENDVPS, ZYDIS_MNEMONIC_VMOVMSKPS, ZYDIS_MNEMONIC_VEXTRACTPS, ZYDIS_MNEMONIC_VBROADCASTSS,
    ZYDIS_MNEMONIC_VHADDPS, ZYDIS_MNEMONIC_VDPPS, ZYDIS_MNEMONIC_VCMPPS, ZYDIS_MNEMONIC_VCMPSS,
    ZYDIS_MNEMONIC_VUCOMISS, ZYDIS_MNEMONIC_VCOMISS, ZYDIS_MNEMONIC_VCVTSI2SS, ZYDIS_MNEMONIC_VCVTTSS2SI,
    ZYDIS_MNEMONIC_VCVTDQ2PS, ZYDIS_MNEMONIC_VCVTTPS2DQ, ZYDIS_MNEMONIC_VCVTSS2SD, ZYDIS_MNEMONIC_VPADDD,
    ZYDIS_MNEMONIC_VPSUBD, ZYDIS_MNEMONIC_VPADDQ, ZYDIS_MNEMONIC_VPSUBQ, ZYDIS_MNEMONIC_VPSLLD,
    ZYDIS_MNEMONIC_VPSRLD, ZYDIS_MNEMONIC_VPSRAD, ZYDIS_MNEMONIC_VPSLLQ, ZYDIS_MNEMONIC_VPSRLQ,
    ZYDIS_MNEMONIC_VPCMPEQD, ZYDIS_MNEMONIC_VPCMPGTD, ZYDIS_MNEMONIC_VPSHUFB, ZYDIS_MNEMONIC_VZEROUPPER,
    /* lift5 additions */
    ZYDIS_MNEMONIC_ANDN, ZYDIS_MNEMONIC_BEXTR, ZYDIS_MNEMONIC_BLSR, ZYDIS_MNEMONIC_BLSI, ZYDIS_MNEMONIC_BLSMSK,
    ZYDIS_MNEMONIC_VPERMILPS, ZYDIS_MNEMONIC_VPERMILPD, ZYDIS_MNEMONIC_VMOVSHDUP, ZYDIS_MNEMONIC_VMOVSLDUP,
    ZYDIS_MNEMONIC_VMOVDDUP, ZYDIS_MNEMONIC_VLDDQU, ZYDIS_MNEMONIC_VXORPD, ZYDIS_MNEMONIC_VANDPD,
    ZYDIS_MNEMONIC_VORPD, ZYDIS_MNEMONIC_VANDNPD, ZYDIS_MNEMONIC_VADDSD, ZYDIS_MNEMONIC_VSUBSD,
    ZYDIS_MNEMONIC_VMULSD, ZYDIS_MNEMONIC_VDIVSD, ZYDIS_MNEMONIC_VADDPD, ZYDIS_MNEMONIC_VSUBPD,
    ZYDIS_MNEMONIC_VMULPD, ZYDIS_MNEMONIC_VDIVPD, ZYDIS_MNEMONIC_VCVTSI2SD, ZYDIS_MNEMONIC_VCVTSD2SS,
    ZYDIS_MNEMONIC_VCVTPS2PD, ZYDIS_MNEMONIC_VCVTPD2PS, ZYDIS_MNEMONIC_VCVTTSD2SI, ZYDIS_MNEMONIC_VPSLLDQ,
    ZYDIS_MNEMONIC_VPSRLDQ, ZYDIS_MNEMONIC_VPBLENDW, ZYDIS_MNEMONIC_VBLENDPD, ZYDIS_MNEMONIC_VPUNPCKLDQ,
    ZYDIS_MNEMONIC_VPUNPCKHDQ, ZYDIS_MNEMONIC_VPUNPCKLQDQ, ZYDIS_MNEMONIC_VPUNPCKHQDQ, ZYDIS_MNEMONIC_VPUNPCKLWD,
    ZYDIS_MNEMONIC_VPUNPCKHWD, ZYDIS_MNEMONIC_VPUNPCKLBW, ZYDIS_MNEMONIC_VPUNPCKHBW, ZYDIS_MNEMONIC_VUNPCKLPD,
    ZYDIS_MNEMONIC_VUNPCKHPD, ZYDIS_MNEMONIC_VPMAXSD, ZYDIS_MNEMONIC_VPMINSD, ZYDIS_MNEMONIC_VPMAXUD,
    ZYDIS_MNEMONIC_VPMINUD, ZYDIS_MNEMONIC_VPINSRD, ZYDIS_MNEMONIC_VPINSRQ, ZYDIS_MNEMONIC_VPEXTRD,
    ZYDIS_MNEMONIC_VPEXTRQ, ZYDIS_MNEMONIC_VINSERTF128, ZYDIS_MNEMONIC_VEXTRACTF128, ZYDIS_MNEMONIC_VPTEST,
    ZYDIS_MNEMONIC_VMOVLPS, ZYDIS_MNEMONIC_VMOVHPS, ZYDIS_MNEMONIC_VPMULLD, ZYDIS_MNEMONIC_VPCMPEQB,
    ZYDIS_MNEMONIC_VPMOVMSKB, ZYDIS_MNEMONIC_VROUNDSS, ZYDIS_MNEMONIC_VROUNDPS,
    ZYDIS_MNEMONIC_VRSQRTPS, ZYDIS_MNEMONIC_VRSQRTSS, ZYDIS_MNEMONIC_VRCPPS, ZYDIS_MNEMONIC_VRCPSS,
    ZYDIS_MNEMONIC_VMOVNTDQ, ZYDIS_MNEMONIC_VMOVNTPS, ZYDIS_MNEMONIC_VMOVNTPD, ZYDIS_MNEMONIC_VPALIGNR, ZYDIS_MNEMONIC_VROUNDSD,
    ZYDIS_MNEMONIC_VROUNDPD, ZYDIS_MNEMONIC_VBLENDVPD, ZYDIS_MNEMONIC_VMOVMSKPD, ZYDIS_MNEMONIC_VPMOVZXBQ, ZYDIS_MNEMONIC_VCVTPS2PH,
    ZYDIS_MNEMONIC_VCVTTPD2DQ, ZYDIS_MNEMONIC_VPMAXSW, ZYDIS_MNEMONIC_VPMINSW, ZYDIS_MNEMONIC_VPCMPGTQ, ZYDIS_MNEMONIC_VLDMXCSR,
    ZYDIS_MNEMONIC_VPMOVSXWD, ZYDIS_MNEMONIC_VPMOVSXBD, ZYDIS_MNEMONIC_VPMOVSXBW, ZYDIS_MNEMONIC_VPMOVSXDQ, ZYDIS_MNEMONIC_VPMOVSXBQ, ZYDIS_MNEMONIC_VPMOVSXWQ, ZYDIS_MNEMONIC_VPMOVZXWQ,
    ZYDIS_MNEMONIC_VPMAXUB, ZYDIS_MNEMONIC_VPMINUB, ZYDIS_MNEMONIC_VPSHUFLW, ZYDIS_MNEMONIC_VPSHUFHW, ZYDIS_MNEMONIC_VADDSUBPS, ZYDIS_MNEMONIC_VPADDUSW, ZYDIS_MNEMONIC_VPERM2F128,
    ZYDIS_MNEMONIC_VDPPD, ZYDIS_MNEMONIC_VCVTDQ2PD, ZYDIS_MNEMONIC_VPMULUDQ, ZYDIS_MNEMONIC_VMAXPD, ZYDIS_MNEMONIC_VMINPD,
    ZYDIS_MNEMONIC_VPCMPISTRI, ZYDIS_MNEMONIC_VPCMPISTRM, ZYDIS_MNEMONIC_VPCMPESTRI, ZYDIS_MNEMONIC_VPCMPESTRM,
    ZYDIS_MNEMONIC_VUCOMISD, ZYDIS_MNEMONIC_VCOMISD, ZYDIS_MNEMONIC_VSQRTSD, ZYDIS_MNEMONIC_VSQRTPD,
    ZYDIS_MNEMONIC_VHADDPD, ZYDIS_MNEMONIC_VPBLENDVB, ZYDIS_MNEMONIC_VPEXTRB, ZYDIS_MNEMONIC_VPEXTRW,
    ZYDIS_MNEMONIC_VPINSRB, ZYDIS_MNEMONIC_VPINSRW, ZYDIS_MNEMONIC_VPACKSSDW, ZYDIS_MNEMONIC_VPACKUSWB,
    ZYDIS_MNEMONIC_VPACKSSWB, ZYDIS_MNEMONIC_VPACKUSDW, ZYDIS_MNEMONIC_VMOVLPD, ZYDIS_MNEMONIC_VMOVHPD,
    ZYDIS_MNEMONIC_VPHADDD, ZYDIS_MNEMONIC_VMOVNTDQA, ZYDIS_MNEMONIC_VSHUFPD, ZYDIS_MNEMONIC_VCVTPS2DQ,
    ZYDIS_MNEMONIC_VPCMPEQQ, ZYDIS_MNEMONIC_VPMOVZXBD, ZYDIS_MNEMONIC_VPMOVZXDQ, ZYDIS_MNEMONIC_VPMOVZXWD,
    ZYDIS_MNEMONIC_VPMOVZXBW, ZYDIS_MNEMONIC_VSTMXCSR, ZYDIS_MNEMONIC_VCVTPH2PS, ZYDIS_MNEMONIC_VPADDW,
    ZYDIS_MNEMONIC_VPSUBW, ZYDIS_MNEMONIC_VPADDB, ZYDIS_MNEMONIC_VPSUBB, ZYDIS_MNEMONIC_VCMPSD, ZYDIS_MNEMONIC_VCMPPD,
    ZYDIS_MNEMONIC_VMAXSD, ZYDIS_MNEMONIC_VMINSD, ZYDIS_MNEMONIC_VCVTTPS2DQ, ZYDIS_MNEMONIC_VPMULLW,
    ZYDIS_MNEMONIC_VPSRLW, ZYDIS_MNEMONIC_VPSLLW, ZYDIS_MNEMONIC_VPSRAW, ZYDIS_MNEMONIC_VPCMPGTB, ZYDIS_MNEMONIC_VPCMPEQW,
};

static int simd_supported(const Insn *x) {
    const ZydisDecodedInstruction *in = &x->in;
    int known = 0;
    for (size_t i = 0; i < sizeof(simd_ok) / sizeof(simd_ok[0]); ++i) if (simd_ok[i] == in->mnemonic) known = 1;
    if (!known) return 0;
    for (int i = 0; i < in->operand_count_visible; ++i) {
        const ZydisDecodedOperand *o = &x->ops[i];
        if (o->type == ZYDIS_OPERAND_TYPE_REGISTER) {
            if (vreg(o->reg.value) < 0 && (gpr_index(o->reg.value) < 0 || o->size < 32)) return 0;
        } else if (o->type == ZYDIS_OPERAND_TYPE_MEMORY) {
            if (!mem_ok(x, o)) return 0;
        } else if (o->type != ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            return 0;
        }
    }
    if ((in->mnemonic == ZYDIS_MNEMONIC_VCMPPS || in->mnemonic == ZYDIS_MNEMONIC_VCMPSS) &&
        x->ops[in->operand_count_visible - 1].imm.value.u > 7)
        return 0;
    /* shifts by an xmm count, vpshufd/vpsll.. 256-bit integer forms (AVX2) do not occur */
    /* shifts by an xmm count: handled (count from the low 64 bits) */
    if (in->mnemonic == ZYDIS_MNEMONIC_VMOVQ && x->ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
        vreg(x->ops[0].reg.value) < 0 && x->ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && vreg(x->ops[1].reg.value) < 0)
        return 0;
    return 1;
}

/* Loads operand i of x as `lanes` 32-bit lanes into the C array named arr. */
static void vload(const Insn *x, int i, const char *arr, int lanes) {
    const ZydisDecodedOperand *o = &x->ops[i];
    if (o->type == ZYDIS_OPERAND_TYPE_MEMORY) {
        char a[200];
        addr_expr(x, o, a, sizeof(a));
        fprintf(out, "      memcpy(%s, (const void *)(uintptr_t)%s, %d);\n", arr, a, lanes * 4);
    } else if (vreg(o->reg.value) >= 0) {
        fprintf(out, "      memcpy(%s, c->v[%d], %d);\n", arr, vreg(o->reg.value), lanes * 4);
    } else { /* a general register: its low 32 or 64 bits */
        fprintf(out, "      { uint64_t g = %s; memcpy(%s, &g, %d); }\n", cname(gpr_index(o->reg.value)), arr, o->size / 8);
    }
}
/* Writes R[0..lanes) to vector register operand i, zeroing the lanes above (VEX). */
static void vstore_reg(const Insn *x, int i, int lanes) {
    int r = vreg(x->ops[i].reg.value);
    fprintf(out, "      memcpy(c->v[%d], R, %d); memset(&c->v[%d][%d], 0, %d);\n", r, lanes * 4, r, lanes, (8 - lanes) * 4);
}
static void vstore_mem(const Insn *x, int i, int bytes) {
    char a[200];
    addr_expr(x, &x->ops[i], a, sizeof(a));
    fprintf(out, "      memcpy((void *)(uintptr_t)%s, R, %d);\n", a, bytes);
}

static int emit_simd(const Insn *x) {
    const ZydisDecodedInstruction *in = &x->in;
    const ZydisDecodedOperand *o = x->ops;
    const int nv = in->operand_count_visible;
    const int L = o[0].size == 256 ? 8 : 4; /* lanes of a packed operation */
    const uint64_t imm = o[nv - 1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE ? o[nv - 1].imm.value.u : 0;
    const int dst_mem = o[0].type == ZYDIS_OPERAND_TYPE_MEMORY;
    const int dst_vec = o[0].type == ZYDIS_OPERAND_TYPE_REGISTER && vreg(o[0].reg.value) >= 0;
    fprintf(out, "    { uint32_t A[8] = {0}, B[8] = {0}, R[8] = {0}; (void)A; (void)B;\n");
    switch (in->mnemonic) {
    case ZYDIS_MNEMONIC_VZEROUPPER:
        for (int i = 0; i < 16; ++i) fprintf(out, "      memset(&c->v[%d][4], 0, 16);\n", i);
        break;
    case ZYDIS_MNEMONIC_VMOVAPS: case ZYDIS_MNEMONIC_VMOVUPS: case ZYDIS_MNEMONIC_VMOVDQA: case ZYDIS_MNEMONIC_VMOVDQU:
    case ZYDIS_MNEMONIC_VMOVAPD: case ZYDIS_MNEMONIC_VMOVUPD: {
        const int l = (dst_mem ? o[1].size : o[0].size) == 256 ? 8 : 4;
        vload(x, 1, "R", l);
        if (dst_mem) vstore_mem(x, 0, l * 4); else vstore_reg(x, 0, l);
        break;
    }
    case ZYDIS_MNEMONIC_VMOVSS: case ZYDIS_MNEMONIC_VMOVSD: {
        const int l = in->mnemonic == ZYDIS_MNEMONIC_VMOVSS ? 1 : 2;
        if (dst_mem) { vload(x, 1, "R", l); vstore_mem(x, 0, l * 4); }
        else if (nv == 2) { vload(x, 1, "R", l); vstore_reg(x, 0, 4); } /* load: upper lanes zero */
        else { vload(x, 1, "R", 4); vload(x, 2, "B", l); fprintf(out, "      memcpy(R, B, %d);\n", l * 4); vstore_reg(x, 0, 4); }
        break;
    }
    case ZYDIS_MNEMONIC_VMOVD: case ZYDIS_MNEMONIC_VMOVQ: {
        const int bytes = in->mnemonic == ZYDIS_MNEMONIC_VMOVD ? 4 : 8;
        if (dst_vec) { vload(x, 1, "R", bytes / 4); fprintf(out, "      memset((uint8_t *)R + %d, 0, %d);\n", bytes, 32 - bytes); vstore_reg(x, 0, 4); }
        else if (dst_mem) { vload(x, 1, "R", bytes / 4); vstore_mem(x, 0, bytes); }
        else { vload(x, 1, "R", bytes / 4);
               fprintf(out, "      { uint64_t g = 0; memcpy(&g, R, %d); %s = g; }\n", bytes, cname(gpr_index(o[0].reg.value))); }
        break;
    }
    case ZYDIS_MNEMONIC_VADDPS: case ZYDIS_MNEMONIC_VSUBPS: case ZYDIS_MNEMONIC_VMULPS: case ZYDIS_MNEMONIC_VDIVPS:
    case ZYDIS_MNEMONIC_VADDSS: case ZYDIS_MNEMONIC_VSUBSS: case ZYDIS_MNEMONIC_VMULSS: case ZYDIS_MNEMONIC_VDIVSS:
    case ZYDIS_MNEMONIC_VMAXPS: case ZYDIS_MNEMONIC_VMINPS: case ZYDIS_MNEMONIC_VMAXSS: case ZYDIS_MNEMONIC_VMINSS: {
        const int scalar = in->mnemonic == ZYDIS_MNEMONIC_VADDSS || in->mnemonic == ZYDIS_MNEMONIC_VSUBSS ||
                           in->mnemonic == ZYDIS_MNEMONIC_VMULSS || in->mnemonic == ZYDIS_MNEMONIC_VDIVSS ||
                           in->mnemonic == ZYDIS_MNEMONIC_VMAXSS || in->mnemonic == ZYDIS_MNEMONIC_VMINSS;
        const char *op = NULL, *fn = NULL;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_VADDPS: case ZYDIS_MNEMONIC_VADDSS: op = "+"; break;
        case ZYDIS_MNEMONIC_VSUBPS: case ZYDIS_MNEMONIC_VSUBSS: op = "-"; break;
        case ZYDIS_MNEMONIC_VMULPS: case ZYDIS_MNEMONIC_VMULSS: op = "*"; break;
        case ZYDIS_MNEMONIC_VDIVPS: case ZYDIS_MNEMONIC_VDIVSS: op = "/"; break;
        case ZYDIS_MNEMONIC_VMAXPS: case ZYDIS_MNEMONIC_VMAXSS: fn = "XMAX"; break;
        default: fn = "XMIN"; break;
        }
        const int l = scalar ? 1 : L;
        vload(x, 1, "A", scalar ? 4 : L);
        vload(x, 2, "B", l);
        if (scalar) fprintf(out, "      memcpy(R, A, 16);\n");
        if (op && l >= 4) /* vector fast path, exact per-lane fallback when a NaN is involved */
            fprintf(out, "      for (int h = 0; h < %d; h += 4) XOPV4(&R[h], &A[h], &B[h], %s);\n", l, op);
        else if (op) fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = XOP(A[i], B[i], %s);\n", l, op);
        else fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = %s(A[i], B[i]);\n", l, fn);
        vstore_reg(x, 0, scalar ? 4 : L);
        break;
    }
    case ZYDIS_MNEMONIC_VSQRTPS: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = XSQRT(A[i]);\n", L); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VSQRTSS: vload(x, 1, "R", 4); vload(x, 2, "B", 1);
        fprintf(out, "      R[0] = XSQRT(B[0]);\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VXORPS: case ZYDIS_MNEMONIC_VANDPS: case ZYDIS_MNEMONIC_VANDNPS: case ZYDIS_MNEMONIC_VORPS:
    case ZYDIS_MNEMONIC_VPXOR: case ZYDIS_MNEMONIC_VPAND: case ZYDIS_MNEMONIC_VPANDN: case ZYDIS_MNEMONIC_VPOR: {
        const char *e = in->mnemonic == ZYDIS_MNEMONIC_VXORPS || in->mnemonic == ZYDIS_MNEMONIC_VPXOR ? "A[i] ^ B[i]" :
                        in->mnemonic == ZYDIS_MNEMONIC_VANDPS || in->mnemonic == ZYDIS_MNEMONIC_VPAND ? "A[i] & B[i]" :
                        in->mnemonic == ZYDIS_MNEMONIC_VORPS || in->mnemonic == ZYDIS_MNEMONIC_VPOR ? "A[i] | B[i]" : "~A[i] & B[i]";
        vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = %s;\n", L, e);
        vstore_reg(x, 0, L);
        break;
    }
    case ZYDIS_MNEMONIC_VPSHUFD: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = A[(i & ~3) + ((0x%llxu >> (2 * (i & 3))) & 3)];\n", L, (unsigned long long)imm);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VSHUFPS: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int h = 0; h < %d; h += 4) { R[h] = A[h + (0x%llxu & 3)]; R[h + 1] = A[h + ((0x%llxu >> 2) & 3)];"
                     " R[h + 2] = B[h + ((0x%llxu >> 4) & 3)]; R[h + 3] = B[h + ((0x%llxu >> 6) & 3)]; }\n",
                L, (unsigned long long)imm, (unsigned long long)imm, (unsigned long long)imm, (unsigned long long)imm);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VUNPCKLPS: case ZYDIS_MNEMONIC_VUNPCKHPS: {
        const int hi = in->mnemonic == ZYDIS_MNEMONIC_VUNPCKHPS ? 2 : 0;
        vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int h = 0; h < %d; h += 4) { R[h] = A[h + %d]; R[h + 1] = B[h + %d]; R[h + 2] = A[h + %d]; R[h + 3] = B[h + %d]; }\n",
                L, hi, hi, hi + 1, hi + 1);
        vstore_reg(x, 0, L);
        break;
    }
    case ZYDIS_MNEMONIC_VMOVHLPS: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      R[0] = B[2]; R[1] = B[3]; R[2] = A[2]; R[3] = A[3];\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VMOVLHPS: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      R[0] = A[0]; R[1] = A[1]; R[2] = B[0]; R[3] = B[1];\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VINSERTPS: {
        vload(x, 1, "R", 4);
        const int mem = o[2].type == ZYDIS_OPERAND_TYPE_MEMORY;
        vload(x, 2, "B", mem ? 1 : 4);
        fprintf(out, "      R[%d] = B[%d];\n", (int)((imm >> 4) & 3), mem ? 0 : (int)(imm >> 6));
        for (int i = 0; i < 4; ++i) if (imm & (1u << i)) fprintf(out, "      R[%d] = 0;\n", i);
        vstore_reg(x, 0, 4);
        break;
    }
    case ZYDIS_MNEMONIC_VBLENDPS: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = (0x%llxu >> i) & 1 ? B[i] : A[i];\n", L, (unsigned long long)imm);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VBLENDVPS: { uint32_t M[1]; (void)M;
        vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      { uint32_t M[8] = {0};\n"); vload(x, 3, "M", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = (M[i] >> 31) ? B[i] : A[i]; }\n", L);
        vstore_reg(x, 0, L); break; }
    case ZYDIS_MNEMONIC_VMOVMSKPS: vload(x, 1, "A", L);
        /* sign bits by vector shifts and one add-reduce (ushr, ushl, addv) instead of lane moves */
        fprintf(out, "      { uint64_t m = 0; for (int h = 0; h < %d; h += 4) { XU4 v; memcpy(&v, &A[h], 16); v = (v >> 31) << (XU4){0, 1, 2, 3};"
                     " m |= (uint64_t)__builtin_reduce_add(v) << h; } %s = m; }\n", L, cname(gpr_index(o[0].reg.value)));
        break;
    case ZYDIS_MNEMONIC_VEXTRACTPS: vload(x, 1, "A", 4);
        fprintf(out, "      R[0] = A[%d];\n", (int)(imm & 3));
        if (dst_mem) vstore_mem(x, 0, 4); else fprintf(out, "      %s = R[0];\n", cname(gpr_index(o[0].reg.value)));
        break;
    case ZYDIS_MNEMONIC_VBROADCASTSS: vload(x, 1, "A", 1);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = A[0];\n", L); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VHADDPS: vload(x, 1, "A", L); vload(x, 2, "B", L);
        /* pairs gathered into two vectors: one vector add (exact per-lane fallback on a NaN as XOPV4) */
        fprintf(out, "      for (int h = 0; h < %d; h += 4) { uint32_t lo[4] = {A[h], A[h + 2], B[h], B[h + 2]}, hi[4] = {A[h + 1], A[h + 3], B[h + 1], B[h + 3]};"
                     " XOPV4(&R[h], lo, hi, +); }\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VDPPS: vload(x, 1, "A", L); vload(x, 2, "B", L);
        /* products masked by imm[7:4], summed (p0 + p1) + (p2 + p3), broadcast by imm[3:0] */
        fprintf(out, "      for (int h = 0; h < %d; h += 4) { uint32_t p[4]; XOPV4(p, &A[h], &B[h], *); for (int i = 0; i < 4; ++i) if (!((0x%llxu >> (4 + i)) & 1)) p[i] = 0;\n"
                     "        uint32_t s = XOP(XOP(p[0], p[1], +), XOP(p[2], p[3], +), +);\n"
                     "        for (int i = 0; i < 4; ++i) R[h + i] = (0x%llxu >> i) & 1 ? s : 0; }\n",
                L, (unsigned long long)imm, (unsigned long long)imm);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VCMPPS: case ZYDIS_MNEMONIC_VCMPSS: {
        const int scalar = in->mnemonic == ZYDIS_MNEMONIC_VCMPSS;
        vload(x, 1, "A", scalar ? 4 : L); vload(x, 2, "B", scalar ? 1 : L);
        if (scalar) fprintf(out, "      memcpy(R, A, 16);\n");
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = XCMP(A[i], B[i], %d) ? ~0u : 0;\n", scalar ? 1 : L, (int)imm);
        vstore_reg(x, 0, scalar ? 4 : L);
        break;
    }
    case ZYDIS_MNEMONIC_VUCOMISS: case ZYDIS_MNEMONIC_VCOMISS:
        vload(x, 0, "A", 1); vload(x, 1, "B", 1);
        fprintf(out, "      { float a = F(A[0]), b = F(B[0]); int un = a != a || b != b;\n"
                     "        zf = un || a == b; pf = un; cf = un || a < b; of = 0; sf = 0; }\n");
        break;
    case ZYDIS_MNEMONIC_VCVTSI2SS: vload(x, 1, "R", 4);
        if (o[2].type == ZYDIS_OPERAND_TYPE_MEMORY) { char a[200]; addr_expr(x, &o[2], a, sizeof(a));
            fprintf(out, "      R[0] = U((float)*(volatile int%u_t *)(uintptr_t)%s);\n", o[2].size, a); }
        else fprintf(out, "      R[0] = U((float)(int%u_t)%s);\n", o[2].size, cname(gpr_index(o[2].reg.value)));
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCVTTSS2SI: vload(x, 1, "A", 1);
        if (o[0].size == 64) fprintf(out, "      %s = XCVTT64(F(A[0]));\n", cname(gpr_index(o[0].reg.value)));
        else fprintf(out, "      %s = (uint32_t)XCVTT32(F(A[0]));\n", cname(gpr_index(o[0].reg.value)));
        break;
    case ZYDIS_MNEMONIC_VCVTDQ2PS: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = U((float)(int32_t)A[i]);\n", L); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VCVTTPS2DQ: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = (uint32_t)XCVTT32(F(A[i]));\n", L); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VCVTSS2SD: vload(x, 1, "R", 4); vload(x, 2, "B", 1);
        fprintf(out, "      { double d = (double)F(B[0]); memcpy(R, &d, 8); }\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPADDD: case ZYDIS_MNEMONIC_VPSUBD: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int i = 0; i < 4; ++i) R[i] = A[i] %c B[i];\n", in->mnemonic == ZYDIS_MNEMONIC_VPADDD ? '+' : '-');
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPADDQ: case ZYDIS_MNEMONIC_VPSUBQ: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int i = 0; i < 2; ++i) { uint64_t a, b, r; memcpy(&a, &A[2 * i], 8); memcpy(&b, &B[2 * i], 8); r = a %c b; memcpy(&R[2 * i], &r, 8); }\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPADDQ ? '+' : '-');
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPSLLD: case ZYDIS_MNEMONIC_VPSRLD: case ZYDIS_MNEMONIC_VPSRAD: vload(x, 1, "A", 4);
        if (o[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) { vload(x, 2, "B", 2);
            fprintf(out, "      { uint64_t n; memcpy(&n, B, 8); for (int i = 0; i < 4; ++i) R[i] = %s; }\n",
                    in->mnemonic == ZYDIS_MNEMONIC_VPSLLD ? "n > 31 ? 0 : A[i] << n" : in->mnemonic == ZYDIS_MNEMONIC_VPSRLD ? "n > 31 ? 0 : A[i] >> n" :
                    "(uint32_t)((int32_t)A[i] >> (n > 31 ? 31 : n))");
            vstore_reg(x, 0, 4); break; }
        if (imm > 31) fprintf(out, "      for (int i = 0; i < 4; ++i) R[i] = %s;\n", in->mnemonic == ZYDIS_MNEMONIC_VPSRAD ? "(uint32_t)((int32_t)A[i] >> 31)" : "0");
        else fprintf(out, in->mnemonic == ZYDIS_MNEMONIC_VPSLLD ? "      for (int i = 0; i < 4; ++i) R[i] = A[i] << %u;\n" :
                          in->mnemonic == ZYDIS_MNEMONIC_VPSRLD ? "      for (int i = 0; i < 4; ++i) R[i] = A[i] >> %u;\n" :
                          "      for (int i = 0; i < 4; ++i) R[i] = (uint32_t)((int32_t)A[i] >> %u);\n", (unsigned)imm);
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPSLLQ: case ZYDIS_MNEMONIC_VPSRLQ: vload(x, 1, "A", 4);
        if (o[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) { vload(x, 2, "B", 2);
            fprintf(out, "      { uint64_t n; memcpy(&n, B, 8); for (int i = 0; i < 2; ++i) { uint64_t a, r; memcpy(&a, &A[2 * i], 8); r = n > 63 ? 0 : a %s n; memcpy(&R[2 * i], &r, 8); } }\n",
                    in->mnemonic == ZYDIS_MNEMONIC_VPSLLQ ? "<<" : ">>");
            vstore_reg(x, 0, 4); break; }
        if (imm > 63) fprintf(out, "      memset(R, 0, 16);\n");
        else fprintf(out, "      for (int i = 0; i < 2; ++i) { uint64_t a, r; memcpy(&a, &A[2 * i], 8); r = a %s %u; memcpy(&R[2 * i], &r, 8); }\n",
                     in->mnemonic == ZYDIS_MNEMONIC_VPSLLQ ? "<<" : ">>", (unsigned)imm);
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPCMPEQD: case ZYDIS_MNEMONIC_VPCMPGTD: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int i = 0; i < 4; ++i) R[i] = %s ? ~0u : 0;\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPCMPEQD ? "A[i] == B[i]" : "(int32_t)A[i] > (int32_t)B[i]");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPSHUFB: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint8_t *a = (const uint8_t *)A, *b = (const uint8_t *)B; uint8_t *r = (uint8_t *)R;\n"
                     "        for (int i = 0; i < 16; ++i) r[i] = (b[i] & 0x80) ? 0 : a[b[i] & 15]; }\n");
        vstore_reg(x, 0, 4); break;
    /* ---- lift5 additions ---- */
    case ZYDIS_MNEMONIC_ANDN: case ZYDIS_MNEMONIC_BEXTR: case ZYDIS_MNEMONIC_BLSR: case ZYDIS_MNEMONIC_BLSI:
    case ZYDIS_MNEMONIC_BLSMSK: {
        const unsigned bits = o[0].size;
        char a1[256], a2[256];
        read_op(x, 1, a1, sizeof(a1));
        if (nv > 2) read_op(x, 2, a2, sizeof(a2)); else a2[0] = 0;
        fprintf(out, "      { uint64_t x = %s & %s, r;\n", a1, mask_of(bits));
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_ANDN: fprintf(out, "        r = (~x & (%s)) & %s; cf = 0; of = 0;\n", a2, mask_of(bits)); break;
        case ZYDIS_MNEMONIC_BEXTR:
            fprintf(out, "        unsigned st = (unsigned)(%s) & 0xff, ln = ((unsigned)(%s) >> 8) & 0xff;\n"
                         "        r = st >= %u ? 0 : (x >> st); if (ln < 64) r &= (1ull << ln) - 1; r &= %s; cf = 0; of = 0;\n",
                    a2, a2, bits, mask_of(bits));
            break;
        case ZYDIS_MNEMONIC_BLSR: fprintf(out, "        r = (x & (x - 1)) & %s; cf = x == 0; of = 0;\n", mask_of(bits)); break;
        case ZYDIS_MNEMONIC_BLSI: fprintf(out, "        r = (x & (0 - x)) & %s; cf = x != 0; of = 0;\n", mask_of(bits)); break;
        default: fprintf(out, "        r = (x ^ (x - 1)) & %s; cf = x == 0; of = 0;\n", mask_of(bits)); break;
        }
        fprintf(out, "        zf = r == 0; sf = (r & %s) != 0;\n", sign_of(bits));
        fprintf(out, "        %s = r; }\n", cname(gpr_index(o[0].reg.value))); /* 32-bit writes zero-extend: r is masked */
        break;
    }
    case ZYDIS_MNEMONIC_VPERMILPS:
        if (o[nv - 1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            vload(x, 1, "A", L);
            fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = A[(i & ~3) + ((0x%llxu >> (2 * (i & 3))) & 3)];\n", L, (unsigned long long)imm);
        } else {
            vload(x, 1, "A", L); vload(x, 2, "B", L);
            fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = A[(i & ~3) + (B[i] & 3)];\n", L);
        }
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPERMILPD:
        vload(x, 1, "A", L);
        if (o[nv - 1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
            fprintf(out, "      for (int q = 0; q < %d; ++q) { int s = (q & ~1) + ((0x%llxu >> q) & 1); R[2 * q] = A[2 * s]; R[2 * q + 1] = A[2 * s + 1]; }\n", L / 2, (unsigned long long)imm);
        else { vload(x, 2, "B", L);
            fprintf(out, "      for (int q = 0; q < %d; ++q) { int s = (q & ~1) + ((B[2 * q] >> 1) & 1); R[2 * q] = A[2 * s]; R[2 * q + 1] = A[2 * s + 1]; }\n", L / 2); }
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VMOVSHDUP: case ZYDIS_MNEMONIC_VMOVSLDUP: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; i += 2) R[i] = R[i + 1] = A[i + %d];\n", L, in->mnemonic == ZYDIS_MNEMONIC_VMOVSHDUP);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VMOVDDUP: vload(x, 1, "A", o[1].type == ZYDIS_OPERAND_TYPE_MEMORY && L == 4 ? 2 : L);
        fprintf(out, "      for (int i = 0; i < %d; i += 4) { R[i] = R[i + 2] = A[i]; R[i + 1] = R[i + 3] = A[i + 1]; }\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VLDDQU: vload(x, 1, "R", L); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VXORPD: case ZYDIS_MNEMONIC_VANDPD: case ZYDIS_MNEMONIC_VORPD: case ZYDIS_MNEMONIC_VANDNPD: {
        const char *e = in->mnemonic == ZYDIS_MNEMONIC_VXORPD ? "A[i] ^ B[i]" : in->mnemonic == ZYDIS_MNEMONIC_VANDPD ? "A[i] & B[i]" :
                        in->mnemonic == ZYDIS_MNEMONIC_VORPD ? "A[i] | B[i]" : "~A[i] & B[i]";
        vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = %s;\n", L, e); vstore_reg(x, 0, L); break;
    }
    case ZYDIS_MNEMONIC_VADDSD: case ZYDIS_MNEMONIC_VSUBSD: case ZYDIS_MNEMONIC_VMULSD: case ZYDIS_MNEMONIC_VDIVSD:
    case ZYDIS_MNEMONIC_VADDPD: case ZYDIS_MNEMONIC_VSUBPD: case ZYDIS_MNEMONIC_VMULPD: case ZYDIS_MNEMONIC_VDIVPD: {
        const int sc = in->mnemonic == ZYDIS_MNEMONIC_VADDSD || in->mnemonic == ZYDIS_MNEMONIC_VSUBSD ||
                       in->mnemonic == ZYDIS_MNEMONIC_VMULSD || in->mnemonic == ZYDIS_MNEMONIC_VDIVSD;
        const char op = (in->mnemonic == ZYDIS_MNEMONIC_VADDSD || in->mnemonic == ZYDIS_MNEMONIC_VADDPD) ? '+' :
                        (in->mnemonic == ZYDIS_MNEMONIC_VSUBSD || in->mnemonic == ZYDIS_MNEMONIC_VSUBPD) ? '-' :
                        (in->mnemonic == ZYDIS_MNEMONIC_VMULSD || in->mnemonic == ZYDIS_MNEMONIC_VMULPD) ? '*' : '/';
        vload(x, 1, "A", sc ? 4 : L); vload(x, 2, "B", sc ? 2 : L);
        if (sc) fprintf(out, "      memcpy(R, A, 16);\n");
        fprintf(out, "      for (int q = 0; q < %d; ++q) { uint64_t a, b, r; memcpy(&a, &A[2 * q], 8); memcpy(&b, &B[2 * q], 8); r = XOPD(a, b, %c); memcpy(&R[2 * q], &r, 8); }\n",
                sc ? 1 : L / 2, op);
        vstore_reg(x, 0, sc ? 4 : L); break;
    }
    case ZYDIS_MNEMONIC_VCVTSI2SD: vload(x, 1, "R", 4);
        if (o[2].type == ZYDIS_OPERAND_TYPE_MEMORY) { char ad[200]; addr_expr(x, &o[2], ad, sizeof(ad));
            fprintf(out, "      { double d = (double)*(volatile int%u_t *)(uintptr_t)%s; memcpy(R, &d, 8); }\n", o[2].size, ad); }
        else fprintf(out, "      { double d = (double)(int%u_t)%s; memcpy(R, &d, 8); }\n", o[2].size, cname(gpr_index(o[2].reg.value)));
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCVTSD2SS: vload(x, 1, "R", 4); vload(x, 2, "B", 2);
        fprintf(out, "      { uint64_t b; memcpy(&b, B, 8); R[0] = XD2F(b); }\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCVTPS2PD: vload(x, 1, "A", L == 8 ? 4 : 2);
        fprintf(out, "      for (int q = 0; q < %d; ++q) { uint64_t r = XF2D(A[q]); memcpy(&R[2 * q], &r, 8); }\n", L == 8 ? 4 : 2);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VCVTPD2PS: { const int n = o[1].size == 256 ? 4 : 2; vload(x, 1, "A", n * 2);
        fprintf(out, "      for (int q = 0; q < %d; ++q) { uint64_t a; memcpy(&a, &A[2 * q], 8); R[q] = XD2F(a); }\n", n);
        vstore_reg(x, 0, 4); break; }
    case ZYDIS_MNEMONIC_VCVTTSD2SI: vload(x, 1, "A", 2);
        fprintf(out, "      { double d; memcpy(&d, A, 8);\n");
        if (o[0].size == 64) fprintf(out, "        %s = (d != d || d >= 9223372036854775808.0 || d < -9223372036854775808.0) ? 0x8000000000000000ull : (uint64_t)(int64_t)d; }\n", cname(gpr_index(o[0].reg.value)));
        else fprintf(out, "        %s = (uint32_t)((d != d || d >= 2147483648.0 || d <= -2147483649.0) ? INT32_MIN : (int32_t)d); }\n", cname(gpr_index(o[0].reg.value)));
        break;
    case ZYDIS_MNEMONIC_VPSLLDQ: case ZYDIS_MNEMONIC_VPSRLDQ: vload(x, 1, "A", 4);
        fprintf(out, "      { const uint8_t *a = (const uint8_t *)A; uint8_t *r = (uint8_t *)R; int n = %d;\n", (int)(imm > 16 ? 16 : imm));
        if (in->mnemonic == ZYDIS_MNEMONIC_VPSLLDQ) fprintf(out, "        for (int i = 0; i < 16; ++i) r[i] = i >= n ? a[i - n] : 0; }\n");
        else fprintf(out, "        for (int i = 0; i < 16; ++i) r[i] = i + n < 16 ? a[i + n] : 0; }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPBLENDW: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint16_t *a = (const uint16_t *)A, *b = (const uint16_t *)B; uint16_t *r = (uint16_t *)R;\n"
                     "        for (int i = 0; i < 8; ++i) r[i] = (0x%llxu >> i) & 1 ? b[i] : a[i]; }\n", (unsigned long long)imm);
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VBLENDPD: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = (0x%llxu >> (i / 2)) & 1 ? B[i] : A[i];\n", L, (unsigned long long)imm);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPUNPCKLDQ: case ZYDIS_MNEMONIC_VPUNPCKHDQ: case ZYDIS_MNEMONIC_VPUNPCKLQDQ: case ZYDIS_MNEMONIC_VPUNPCKHQDQ:
    case ZYDIS_MNEMONIC_VPUNPCKLWD: case ZYDIS_MNEMONIC_VPUNPCKHWD: case ZYDIS_MNEMONIC_VPUNPCKLBW: case ZYDIS_MNEMONIC_VPUNPCKHBW:
    case ZYDIS_MNEMONIC_VUNPCKLPD: case ZYDIS_MNEMONIC_VUNPCKHPD: {
        int w = 4, hi = 0;
        switch (in->mnemonic) {
        case ZYDIS_MNEMONIC_VPUNPCKHDQ: hi = 1; break;
        case ZYDIS_MNEMONIC_VPUNPCKLQDQ: case ZYDIS_MNEMONIC_VUNPCKLPD: w = 8; break;
        case ZYDIS_MNEMONIC_VPUNPCKHQDQ: case ZYDIS_MNEMONIC_VUNPCKHPD: w = 8; hi = 1; break;
        case ZYDIS_MNEMONIC_VPUNPCKLWD: w = 2; break;
        case ZYDIS_MNEMONIC_VPUNPCKHWD: w = 2; hi = 1; break;
        case ZYDIS_MNEMONIC_VPUNPCKLBW: w = 1; break;
        case ZYDIS_MNEMONIC_VPUNPCKHBW: w = 1; hi = 1; break;
        default: break;
        }
        vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int h = 0; h < %d; h += 16) { const uint8_t *a = (const uint8_t *)A + h, *b = (const uint8_t *)B + h; uint8_t *r = (uint8_t *)R + h;\n"
                     "        for (int k = 0; k < 8 / %d; ++k) { memcpy(r + 2 * k * %d, a + %d + k * %d, %d); memcpy(r + (2 * k + 1) * %d, b + %d + k * %d, %d); } }\n",
                L * 4, w, w, hi * 8, w, w, w, hi * 8, w, w);
        vstore_reg(x, 0, L); break;
    }
    case ZYDIS_MNEMONIC_VPMAXSD: case ZYDIS_MNEMONIC_VPMINSD: case ZYDIS_MNEMONIC_VPMAXUD: case ZYDIS_MNEMONIC_VPMINUD: {
        const char *t = (in->mnemonic == ZYDIS_MNEMONIC_VPMAXSD || in->mnemonic == ZYDIS_MNEMONIC_VPMINSD) ? "int32_t" : "uint32_t";
        const char *cmpop = (in->mnemonic == ZYDIS_MNEMONIC_VPMAXSD || in->mnemonic == ZYDIS_MNEMONIC_VPMAXUD) ? ">" : "<";
        vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int i = 0; i < 4; ++i) R[i] = (%s)A[i] %s (%s)B[i] ? A[i] : B[i];\n", t, cmpop, t);
        vstore_reg(x, 0, 4); break;
    }
    case ZYDIS_MNEMONIC_VPMULLD: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int i = 0; i < 4; ++i) R[i] = A[i] * B[i];\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPCMPEQB: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint8_t *a = (const uint8_t *)A, *b = (const uint8_t *)B; uint8_t *r = (uint8_t *)R; for (int i = 0; i < 16; ++i) r[i] = a[i] == b[i] ? 0xff : 0; }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPMOVMSKB: vload(x, 1, "A", 4);
        fprintf(out, "      { const uint8_t *a = (const uint8_t *)A; uint64_t m = 0; for (int i = 0; i < 16; ++i) m |= (uint64_t)(a[i] >> 7) << i; %s = m; }\n",
                cname(gpr_index(o[0].reg.value)));
        break;
    case ZYDIS_MNEMONIC_VPINSRD: case ZYDIS_MNEMONIC_VPINSRQ: {
        const int q = in->mnemonic == ZYDIS_MNEMONIC_VPINSRQ;
        vload(x, 1, "R", 4); vload(x, 2, "B", q ? 2 : 1);
        fprintf(out, "      memcpy(&R[%d], B, %d);\n", q ? (int)(imm & 1) * 2 : (int)(imm & 3), q ? 8 : 4);
        vstore_reg(x, 0, 4); break;
    }
    case ZYDIS_MNEMONIC_VPEXTRD: case ZYDIS_MNEMONIC_VPEXTRQ: {
        const int q = in->mnemonic == ZYDIS_MNEMONIC_VPEXTRQ;
        vload(x, 1, "A", 4);
        fprintf(out, "      memcpy(R, &A[%d], %d);\n", q ? (int)(imm & 1) * 2 : (int)(imm & 3), q ? 8 : 4);
        if (dst_mem) vstore_mem(x, 0, q ? 8 : 4);
        else fprintf(out, "      { uint64_t g = 0; memcpy(&g, R, %d); %s = g; }\n", q ? 8 : 4, cname(gpr_index(o[0].reg.value)));
        break;
    }
    case ZYDIS_MNEMONIC_VINSERTF128: vload(x, 1, "R", 8); vload(x, 2, "B", 4);
        fprintf(out, "      memcpy(&R[%d], B, 16);\n", (int)(imm & 1) * 4); vstore_reg(x, 0, 8); break;
    case ZYDIS_MNEMONIC_VEXTRACTF128: vload(x, 1, "A", 8);
        fprintf(out, "      memcpy(R, &A[%d], 16);\n", (int)(imm & 1) * 4);
        if (dst_mem) vstore_mem(x, 0, 16); else vstore_reg(x, 0, 4);
        break;
    case ZYDIS_MNEMONIC_VPTEST: vload(x, 0, "A", L); vload(x, 1, "B", L);
        fprintf(out, "      { uint32_t z = 0, cc = 0; for (int i = 0; i < %d; ++i) { z |= A[i] & B[i]; cc |= ~A[i] & B[i]; } zf = z == 0; cf = cc == 0; of = sf = pf = 0; }\n", L);
        break;
    case ZYDIS_MNEMONIC_VMOVLPS: case ZYDIS_MNEMONIC_VMOVHPS: {
        const int hi = in->mnemonic == ZYDIS_MNEMONIC_VMOVHPS;
        if (dst_mem) { vload(x, 1, "A", 4); fprintf(out, "      memcpy(R, &A[%d], 8);\n", hi * 2); vstore_mem(x, 0, 8); }
        else { vload(x, 1, "R", 4); vload(x, 2, "B", 2); fprintf(out, "      memcpy(&R[%d], B, 8);\n", hi * 2); vstore_reg(x, 0, 4); }
        break;
    }
    case ZYDIS_MNEMONIC_VROUNDSS: case ZYDIS_MNEMONIC_VROUNDPS: {
        const int sc = in->mnemonic == ZYDIS_MNEMONIC_VROUNDSS;
        static const char *fn[4] = {"rintf", "floorf", "ceilf", "truncf"};
        /* imm bit 2: MXCSR rounding; the game keeps the default (nearest) -> rintf */
        const uint64_t rimm = (imm & 4) ? 0 : imm;
#define imm rimm
        if (sc) { vload(x, 1, "R", 4); vload(x, 2, "B", 1); fprintf(out, "      R[0] = XRND(B[0], %s);\n", fn[imm & 3]); vstore_reg(x, 0, 4); }
        else { vload(x, 1, "A", L); fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = XRND(A[i], %s);\n", L, fn[imm & 3]); vstore_reg(x, 0, L); }
        break;
#undef imm
    }
    case ZYDIS_MNEMONIC_VUCOMISD: case ZYDIS_MNEMONIC_VCOMISD:
        vload(x, 0, "A", 2); vload(x, 1, "B", 2);
        fprintf(out, "      { double a, b; memcpy(&a, A, 8); memcpy(&b, B, 8); int un = a != a || b != b;\n"
                     "        zf = un || a == b; pf = un; cf = un || a < b; of = 0; sf = 0; }\n");
        break;
    case ZYDIS_MNEMONIC_VSQRTSD: vload(x, 1, "R", 4); vload(x, 2, "B", 2);
        fprintf(out, "      { uint64_t b; memcpy(&b, B, 8); b = DNAN(b) ? (b | 0x0008000000000000ull) : XDEFD(UD(sqrt(FD(b)))); memcpy(R, &b, 8); }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VSQRTPD: vload(x, 1, "A", L);
        fprintf(out, "      for (int q = 0; q < %d; ++q) { uint64_t b; memcpy(&b, &A[2 * q], 8); b = DNAN(b) ? (b | 0x0008000000000000ull) : XDEFD(UD(sqrt(FD(b)))); memcpy(&R[2 * q], &b, 8); }\n", L / 2);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VHADDPD: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int h = 0; h < %d; h += 4) { uint64_t a0, a1, b0, b1, r0, r1; memcpy(&a0, &A[h], 8); memcpy(&a1, &A[h + 2], 8); memcpy(&b0, &B[h], 8); memcpy(&b1, &B[h + 2], 8);\n"
                     "        r0 = XOPD(a0, a1, +); r1 = XOPD(b0, b1, +); memcpy(&R[h], &r0, 8); memcpy(&R[h + 2], &r1, 8); }\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPBLENDVB: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { uint32_t M[8] = {0};\n"); vload(x, 3, "M", 4);
        fprintf(out, "      const uint8_t *a = (const uint8_t *)A, *b = (const uint8_t *)B, *m = (const uint8_t *)M; uint8_t *r = (uint8_t *)R; for (int i = 0; i < 16; ++i) r[i] = (m[i] & 0x80) ? b[i] : a[i]; }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPEXTRB: case ZYDIS_MNEMONIC_VPEXTRW: {
        const int w = in->mnemonic == ZYDIS_MNEMONIC_VPEXTRB ? 1 : 2;
        vload(x, 1, "A", 4);
        fprintf(out, "      R[0] = 0; memcpy(R, (const uint8_t *)A + %d, %d);\n", (int)(imm & (16 / w - 1)) * w, w);
        if (dst_mem) vstore_mem(x, 0, w); else fprintf(out, "      %s = R[0];\n", cname(gpr_index(o[0].reg.value)));
        break;
    }
    case ZYDIS_MNEMONIC_VPINSRB: case ZYDIS_MNEMONIC_VPINSRW: {
        const int w = in->mnemonic == ZYDIS_MNEMONIC_VPINSRB ? 1 : 2;
        vload(x, 1, "R", 4);
        if (o[2].type == ZYDIS_OPERAND_TYPE_MEMORY) vload(x, 2, "B", 1); else fprintf(out, "      { uint32_t g = (uint32_t)%s; memcpy(B, &g, 4); }\n", cname(gpr_index(o[2].reg.value)));
        fprintf(out, "      memcpy((uint8_t *)R + %d, B, %d);\n", (int)(imm & (16 / w - 1)) * w, w);
        vstore_reg(x, 0, 4); break;
    }
    case ZYDIS_MNEMONIC_VPACKSSDW: case ZYDIS_MNEMONIC_VPACKUSDW: case ZYDIS_MNEMONIC_VPACKSSWB: case ZYDIS_MNEMONIC_VPACKUSWB: {
        vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        const int dw = in->mnemonic == ZYDIS_MNEMONIC_VPACKSSDW || in->mnemonic == ZYDIS_MNEMONIC_VPACKUSDW;
        const int us = in->mnemonic == ZYDIS_MNEMONIC_VPACKUSDW || in->mnemonic == ZYDIS_MNEMONIC_VPACKUSWB;
        if (dw) fprintf(out, "      { const int32_t *a = (const int32_t *)A, *b = (const int32_t *)B; %s *r = (%s *)R;\n"
                             "        for (int i = 0; i < 8; ++i) { int32_t v = i < 4 ? a[i] : b[i - 4]; r[i] = v < %d ? %d : v > %d ? %d : v; } }\n",
                        us ? "uint16_t" : "int16_t", us ? "uint16_t" : "int16_t", us ? 0 : -32768, us ? 0 : -32768, us ? 65535 : 32767, us ? 65535 : 32767);
        else fprintf(out, "      { const int16_t *a = (const int16_t *)A, *b = (const int16_t *)B; %s *r = (%s *)R;\n"
                          "        for (int i = 0; i < 16; ++i) { int16_t v = i < 8 ? a[i] : b[i - 8]; r[i] = v < %d ? %d : v > %d ? %d : v; } }\n",
                     us ? "uint8_t" : "int8_t", us ? "uint8_t" : "int8_t", us ? 0 : -128, us ? 0 : -128, us ? 255 : 127, us ? 255 : 127);
        vstore_reg(x, 0, 4); break;
    }
    case ZYDIS_MNEMONIC_VMOVLPD: case ZYDIS_MNEMONIC_VMOVHPD: {
        const int hi = in->mnemonic == ZYDIS_MNEMONIC_VMOVHPD;
        if (dst_mem) { vload(x, 1, "A", 4); fprintf(out, "      memcpy(R, &A[%d], 8);\n", hi * 2); vstore_mem(x, 0, 8); }
        else { vload(x, 1, "R", 4); vload(x, 2, "B", 2); fprintf(out, "      memcpy(&R[%d], B, 8);\n", hi * 2); vstore_reg(x, 0, 4); }
        break;
    }
    case ZYDIS_MNEMONIC_VPHADDD: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      R[0] = A[0] + A[1]; R[1] = A[2] + A[3]; R[2] = B[0] + B[1]; R[3] = B[2] + B[3];\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VMOVNTDQA: vload(x, 1, "R", L); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VSHUFPD: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int h = 0; h < %d; h += 4) { int k = h / 4; memcpy(&R[h], &A[h + 2 * ((0x%llxu >> (2 * k)) & 1)], 8); memcpy(&R[h + 2], &B[h + 2 * ((0x%llxu >> (2 * k + 1)) & 1)], 8); }\n",
                L, (unsigned long long)imm, (unsigned long long)imm);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VCVTPS2DQ: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) { float f = F(A[i]); R[i] = (f != f || f >= 2147483648.0f || f < -2147483648.0f) ? 0x80000000u : (uint32_t)(int32_t)rintf(f); }\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPCMPEQQ: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int q = 0; q < 2; ++q) { uint32_t v = (A[2 * q] == B[2 * q] && A[2 * q + 1] == B[2 * q + 1]) ? ~0u : 0; R[2 * q] = R[2 * q + 1] = v; }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPMOVZXBD: case ZYDIS_MNEMONIC_VPMOVZXDQ: case ZYDIS_MNEMONIC_VPMOVZXWD: case ZYDIS_MNEMONIC_VPMOVZXBW: {
        int sw = 1, dw = 4;
        if (in->mnemonic == ZYDIS_MNEMONIC_VPMOVZXDQ) { sw = 4; dw = 8; } else if (in->mnemonic == ZYDIS_MNEMONIC_VPMOVZXWD) { sw = 2; dw = 4; } else if (in->mnemonic == ZYDIS_MNEMONIC_VPMOVZXBW) { sw = 1; dw = 2; }
        const int cnt = 16 / dw;
        vload(x, 1, "A", (cnt * sw + 3) / 4 ? (cnt * sw + 3) / 4 : 1);
        fprintf(out, "      memset(R, 0, 16); for (int i = 0; i < %d; ++i) { uint64_t v = 0; memcpy(&v, (const uint8_t *)A + i * %d, %d); memcpy((uint8_t *)R + i * %d, &v, %d); }\n", cnt, sw, sw, dw, dw);
        vstore_reg(x, 0, 4); break;
    }
    case ZYDIS_MNEMONIC_VSTMXCSR: fprintf(out, "      R[0] = rt_stmxcsr();\n"); vstore_mem(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCVTPH2PS: vload(x, 1, "A", L / 2);
        fprintf(out, "      for (int i = 0; i < %d; ++i) { uint16_t h; memcpy(&h, (const uint8_t *)A + 2 * i, 2); R[i] = XH2F(h); }\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPADDW: case ZYDIS_MNEMONIC_VPSUBW: case ZYDIS_MNEMONIC_VPMULLW: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint16_t *a = (const uint16_t *)A, *b = (const uint16_t *)B; uint16_t *r = (uint16_t *)R; for (int i = 0; i < 8; ++i) r[i] = (uint16_t)(a[i] %c b[i]); }\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPADDW ? '+' : in->mnemonic == ZYDIS_MNEMONIC_VPSUBW ? '-' : '*');
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPADDB: case ZYDIS_MNEMONIC_VPSUBB: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint8_t *a = (const uint8_t *)A, *b = (const uint8_t *)B; uint8_t *r = (uint8_t *)R; for (int i = 0; i < 16; ++i) r[i] = (uint8_t)(a[i] %c b[i]); }\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPADDB ? '+' : '-');
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPCMPGTB: case ZYDIS_MNEMONIC_VPCMPEQW: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        if (in->mnemonic == ZYDIS_MNEMONIC_VPCMPGTB) fprintf(out, "      { const int8_t *a = (const int8_t *)A, *b = (const int8_t *)B; uint8_t *r = (uint8_t *)R; for (int i = 0; i < 16; ++i) r[i] = a[i] > b[i] ? 0xff : 0; }\n");
        else fprintf(out, "      { const uint16_t *a = (const uint16_t *)A, *b = (const uint16_t *)B; uint16_t *r = (uint16_t *)R; for (int i = 0; i < 8; ++i) r[i] = a[i] == b[i] ? 0xffff : 0; }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPSRLW: case ZYDIS_MNEMONIC_VPSLLW: case ZYDIS_MNEMONIC_VPSRAW: vload(x, 1, "A", 4);
        if (o[2].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) fprintf(out, "      { uint64_t n = %llu;\n", (unsigned long long)imm);
        else { vload(x, 2, "B", 2); fprintf(out, "      { uint64_t n; memcpy(&n, B, 8);\n"); }
        fprintf(out, "        const uint16_t *a = (const uint16_t *)A; uint16_t *r = (uint16_t *)R; for (int i = 0; i < 8; ++i) r[i] = %s; }\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPSRLW ? "n > 15 ? 0 : (uint16_t)(a[i] >> n)" : in->mnemonic == ZYDIS_MNEMONIC_VPSLLW ? "n > 15 ? 0 : (uint16_t)(a[i] << n)" :
                "(uint16_t)((int16_t)a[i] >> (n > 15 ? 15 : n))");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCMPSD: case ZYDIS_MNEMONIC_VCMPPD: {
        if (imm > 7) { fprintf(out, "    }\n"); return 0; }
        const int sc = in->mnemonic == ZYDIS_MNEMONIC_VCMPSD;
        vload(x, 1, "A", sc ? 4 : L); vload(x, 2, "B", sc ? 2 : L);
        if (sc) fprintf(out, "      memcpy(R, A, 16);\n");
        fprintf(out, "      for (int q = 0; q < %d; ++q) { uint64_t a, b, r; memcpy(&a, &A[2 * q], 8); memcpy(&b, &B[2 * q], 8); r = XCMPD(a, b, %d) ? ~0ull : 0; memcpy(&R[2 * q], &r, 8); }\n",
                sc ? 1 : L / 2, (int)imm);
        vstore_reg(x, 0, sc ? 4 : L); break;
    }
    case ZYDIS_MNEMONIC_VMAXSD: case ZYDIS_MNEMONIC_VMINSD: vload(x, 1, "R", 4); vload(x, 2, "B", 2);
        fprintf(out, "      { double a, b; memcpy(&a, R, 8); memcpy(&b, B, 8); if (!(a %s b)) memcpy(R, B, 8); }\n", in->mnemonic == ZYDIS_MNEMONIC_VMAXSD ? ">" : "<");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VMOVNTDQ: case ZYDIS_MNEMONIC_VMOVNTPS: case ZYDIS_MNEMONIC_VMOVNTPD: {
        const int l = o[1].size == 256 ? 8 : 4; vload(x, 1, "R", l); vstore_mem(x, 0, l * 4); break; }
    case ZYDIS_MNEMONIC_VPALIGNR: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { uint8_t t[32]; memcpy(t, B, 16); memcpy(t + 16, A, 16); for (int i = 0; i < 16; ++i) ((uint8_t *)R)[i] = i + %d < 32 ? t[i + %d] : 0; }\n",
                (int)imm, (int)imm);
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VROUNDSD: case ZYDIS_MNEMONIC_VROUNDPD: {
        static const char *fd[4] = {"rint", "floor", "ceil", "trunc"};
        const int m = (imm & 4) ? 0 : (int)(imm & 3);
        if (in->mnemonic == ZYDIS_MNEMONIC_VROUNDSD) { vload(x, 1, "R", 4); vload(x, 2, "B", 2);
            fprintf(out, "      { uint64_t b; memcpy(&b, B, 8); b = DNAN(b) ? (b | 0x0008000000000000ull) : UD(%s(FD(b))); memcpy(R, &b, 8); }\n", fd[m]); vstore_reg(x, 0, 4); }
        else { vload(x, 1, "A", L);
            fprintf(out, "      for (int q = 0; q < %d; ++q) { uint64_t b; memcpy(&b, &A[2 * q], 8); b = DNAN(b) ? (b | 0x0008000000000000ull) : UD(%s(FD(b))); memcpy(&R[2 * q], &b, 8); }\n", L / 2, fd[m]);
            vstore_reg(x, 0, L); }
        break; }
    case ZYDIS_MNEMONIC_VBLENDVPD: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      { uint32_t M[8] = {0};\n"); vload(x, 3, "M", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = (M[i | 1] >> 31) ? B[i] : A[i]; }\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VMOVMSKPD: vload(x, 1, "A", L);
        fprintf(out, "      { uint64_t m = 0; for (int i = 0; i < %d; ++i) m |= (uint64_t)(A[2 * i + 1] >> 31) << i; %s = m; }\n", L / 2, cname(gpr_index(o[0].reg.value)));
        break;
    case ZYDIS_MNEMONIC_VPMOVZXBQ: vload(x, 1, "A", 1);
        fprintf(out, "      memset(R, 0, 16); { uint64_t v0 = ((const uint8_t *)A)[0], v1 = ((const uint8_t *)A)[1]; memcpy(R, &v0, 8); memcpy(&R[2], &v1, 8); }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCVTPS2PH: { const int cnt = o[1].size == 256 ? 8 : 4; vload(x, 1, "A", cnt);
        fprintf(out, "      memset(R, 0, 16); for (int i = 0; i < %d; ++i) { uint16_t h = XF2H(A[i], %d); memcpy((uint8_t *)R + 2 * i, &h, 2); }\n", cnt, (imm & 4) ? 0 : (int)(imm & 3));
        if (dst_mem) vstore_mem(x, 0, cnt * 2); else vstore_reg(x, 0, 4);
        break; }
    case ZYDIS_MNEMONIC_VCVTTPD2DQ: { const int cnt = o[1].size == 256 ? 4 : 2; vload(x, 1, "A", cnt * 2);
        fprintf(out, "      memset(R, 0, 16); for (int q = 0; q < %d; ++q) { double d; memcpy(&d, &A[2 * q], 8); R[q] = (uint32_t)((d != d || d >= 2147483648.0 || d <= -2147483649.0) ? INT32_MIN : (int32_t)d); }\n", cnt);
        vstore_reg(x, 0, 4); break; }
    case ZYDIS_MNEMONIC_VPMAXSW: case ZYDIS_MNEMONIC_VPMINSW: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const int16_t *a = (const int16_t *)A, *b = (const int16_t *)B; int16_t *r = (int16_t *)R; for (int i = 0; i < 8; ++i) r[i] = a[i] %s b[i] ? a[i] : b[i]; }\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPMAXSW ? ">" : "<");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPCMPGTQ: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int q = 0; q < 2; ++q) { int64_t a, b; memcpy(&a, &A[2 * q], 8); memcpy(&b, &B[2 * q], 8); uint32_t v = a > b ? ~0u : 0; R[2 * q] = R[2 * q + 1] = v; }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VCVTDQ2PD: vload(x, 1, "A", L / 2);
        fprintf(out, "      for (int q = 0; q < %d; ++q) { double d = (double)(int32_t)A[q]; memcpy(&R[2 * q], &d, 8); }\n", L / 2); vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPMULUDQ: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      for (int q = 0; q < 2; ++q) { uint64_t r = (uint64_t)A[2 * q] * B[2 * q]; memcpy(&R[2 * q], &r, 8); }\n"); vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VMAXPD: case ZYDIS_MNEMONIC_VMINPD: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int q = 0; q < %d; ++q) { double a, b; memcpy(&a, &A[2 * q], 8); memcpy(&b, &B[2 * q], 8); memcpy(&R[2 * q], (a %s b) ? &A[2 * q] : &B[2 * q], 8); }\n",
                L / 2, in->mnemonic == ZYDIS_MNEMONIC_VMAXPD ? ">" : "<");
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPMOVSXWD: case ZYDIS_MNEMONIC_VPMOVSXBD: case ZYDIS_MNEMONIC_VPMOVSXBW: case ZYDIS_MNEMONIC_VPMOVSXDQ:
    case ZYDIS_MNEMONIC_VPMOVSXBQ: case ZYDIS_MNEMONIC_VPMOVSXWQ: case ZYDIS_MNEMONIC_VPMOVZXWQ: {
        int sw = 2, dw = 4, sg = 1;
        switch (in->mnemonic) { case ZYDIS_MNEMONIC_VPMOVSXBD: sw = 1; dw = 4; break; case ZYDIS_MNEMONIC_VPMOVSXBW: sw = 1; dw = 2; break;
        case ZYDIS_MNEMONIC_VPMOVSXDQ: sw = 4; dw = 8; break; case ZYDIS_MNEMONIC_VPMOVSXBQ: sw = 1; dw = 8; break;
        case ZYDIS_MNEMONIC_VPMOVSXWQ: sw = 2; dw = 8; break; case ZYDIS_MNEMONIC_VPMOVZXWQ: sw = 2; dw = 8; sg = 0; break; default: break; }
        const int cnt = 16 / dw; vload(x, 1, "A", (cnt * sw + 3) / 4);
        fprintf(out, "      memset(R, 0, 16); for (int i = 0; i < %d; ++i) { int64_t v; ", cnt);
        if (sg) fprintf(out, "%s", sw == 1 ? "v = ((const int8_t *)A)[i];" : sw == 2 ? "v = ((const int16_t *)A)[i];" : "v = ((const int32_t *)A)[i];");
        else fprintf(out, "%s", sw == 1 ? "v = ((const uint8_t *)A)[i];" : sw == 2 ? "v = ((const uint16_t *)A)[i];" : "v = ((const uint32_t *)A)[i];");
        fprintf(out, " memcpy((uint8_t *)R + i * %d, &v, %d); }\n", dw, dw);
        vstore_reg(x, 0, 4); break; }
    case ZYDIS_MNEMONIC_VPMAXUB: case ZYDIS_MNEMONIC_VPMINUB: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint8_t *a = (const uint8_t *)A, *b = (const uint8_t *)B; uint8_t *r = (uint8_t *)R; for (int i = 0; i < 16; ++i) r[i] = a[i] %s b[i] ? a[i] : b[i]; }\n",
                in->mnemonic == ZYDIS_MNEMONIC_VPMAXUB ? ">" : "<");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPSHUFLW: case ZYDIS_MNEMONIC_VPSHUFHW: { const int hi = in->mnemonic == ZYDIS_MNEMONIC_VPSHUFHW; vload(x, 1, "A", 4);
        fprintf(out, "      { const uint16_t *a = (const uint16_t *)A; uint16_t *r = (uint16_t *)R; memcpy(R, A, 16); for (int i = 0; i < 4; ++i) r[%d + i] = a[%d + ((0x%llxu >> (2 * i)) & 3)]; }\n",
                hi * 4, hi * 4, (unsigned long long)imm);
        vstore_reg(x, 0, 4); break; }
    case ZYDIS_MNEMONIC_VADDSUBPS: vload(x, 1, "A", L); vload(x, 2, "B", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = (i & 1) ? XOP(A[i], B[i], +) : XOP(A[i], B[i], -);\n", L);
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VPADDUSW: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { const uint16_t *a = (const uint16_t *)A, *b = (const uint16_t *)B; uint16_t *r = (uint16_t *)R; for (int i = 0; i < 8; ++i) { uint32_t v = (uint32_t)a[i] + b[i]; r[i] = v > 0xffff ? 0xffff : (uint16_t)v; } }\n");
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPERM2F128: vload(x, 1, "A", 8); vload(x, 2, "B", 8);
        fprintf(out, "      { const uint32_t *src[4] = {A, A + 4, B, B + 4}; for (int h = 0; h < 2; ++h) { unsigned c4 = (0x%llxu >> (4 * h)) & 0xf;\n"
                     "        if (c4 & 8) memset(&R[4 * h], 0, 16); else memcpy(&R[4 * h], src[c4 & 3], 16); } }\n", (unsigned long long)imm);
        vstore_reg(x, 0, 8); break;
    case ZYDIS_MNEMONIC_VLDMXCSR: { char a[200]; addr_expr(x, &o[0], a, sizeof(a)); /* FTZ/DAZ and rounding -> FPCR (rt_arm64.c) */
        fprintf(out, "      rt_ldmxcsr(*(volatile uint32_t *)(uintptr_t)%s);\n", a); break; }
    case ZYDIS_MNEMONIC_VDPPD: vload(x, 1, "A", 4); vload(x, 2, "B", 4);
        fprintf(out, "      { uint64_t a0, a1, b0, b1, p0 = 0, p1 = 0, s; memcpy(&a0, A, 8); memcpy(&a1, &A[2], 8); memcpy(&b0, B, 8); memcpy(&b1, &B[2], 8);\n"
                     "        if (0x%llxu & 0x10) p0 = XOPD(a0, b0, *); if (0x%llxu & 0x20) p1 = XOPD(a1, b1, *); s = XOPD(p0, p1, +);\n"
                     "        uint64_t z = 0; memcpy(R, (0x%llxu & 1) ? &s : &z, 8); memcpy(&R[2], (0x%llxu & 2) ? &s : &z, 8); }\n",
                (unsigned long long)imm, (unsigned long long)imm, (unsigned long long)imm, (unsigned long long)imm);
        vstore_reg(x, 0, 4); break;
    case ZYDIS_MNEMONIC_VPCMPISTRI: case ZYDIS_MNEMONIC_VPCMPISTRM: case ZYDIS_MNEMONIC_VPCMPESTRI: case ZYDIS_MNEMONIC_VPCMPESTRM: {
        const int expl = in->mnemonic == ZYDIS_MNEMONIC_VPCMPESTRI || in->mnemonic == ZYDIS_MNEMONIC_VPCMPESTRM;
        const int mask = in->mnemonic == ZYDIS_MNEMONIC_VPCMPISTRM || in->mnemonic == ZYDIS_MNEMONIC_VPCMPESTRM;
        vload(x, 0, "A", 4); vload(x, 1, "B", 4);
        if (expl) fprintf(out, "      { int la = XELEN((int64_t)(int32_t)c->rax, %d), lb = XELEN((int64_t)(int32_t)c->rdx, %d);\n", (imm & 1) ? 8 : 16, (imm & 1) ? 8 : 16);
        else fprintf(out, "      { int la = XILEN(A, %d), lb = XILEN(B, %d);\n", (int)(imm & 1), (int)(imm & 1));
        fprintf(out, "        int fl[4]; uint32_t r2 = XPCMPSTR(A, B, la, lb, %d, fl); cf = fl[0]; zf = fl[1]; sf = fl[2]; of = fl[3]; pf = 0;\n", (int)imm);
        const int n = (imm & 1) ? 8 : 16;
        if (!mask) {
            if (imm & 0x40) fprintf(out, "        c->rcx = r2 ? (uint64_t)(31 - __builtin_clz(r2)) : %d; }\n", n);
            else fprintf(out, "        c->rcx = r2 ? (uint64_t)__builtin_ctz(r2) : %d; }\n", n);
        } else {
            if (imm & 0x40) {
                if (n == 16) fprintf(out, "        for (int i = 0; i < 16; ++i) ((uint8_t *)R)[i] = (r2 >> i) & 1 ? 0xff : 0;\n");
                else fprintf(out, "        for (int i = 0; i < 8; ++i) ((uint16_t *)R)[i] = (r2 >> i) & 1 ? 0xffff : 0;\n");
            } else fprintf(out, "        R[0] = r2;\n");
            fprintf(out, "        memcpy(c->v[0], R, 16); memset(&c->v[0][4], 0, 16); }\n");
        }
        break;
    }
    case ZYDIS_MNEMONIC_VRSQRTPS: case ZYDIS_MNEMONIC_VRCPPS: vload(x, 1, "A", L);
        fprintf(out, "      for (int i = 0; i < %d; ++i) R[i] = %s(A[i]);\n", L, in->mnemonic == ZYDIS_MNEMONIC_VRSQRTPS ? "XRSQRT" : "XRCP");
        vstore_reg(x, 0, L); break;
    case ZYDIS_MNEMONIC_VRSQRTSS: case ZYDIS_MNEMONIC_VRCPSS: vload(x, 1, "R", 4); vload(x, 2, "B", 1);
        fprintf(out, "      R[0] = %s(B[0]);\n", in->mnemonic == ZYDIS_MNEMONIC_VRSQRTSS ? "XRSQRT" : "XRCP");
        vstore_reg(x, 0, 4); break;
    default:
        fprintf(out, "    }\n");
        return 0;
    }
    fprintf(out, "    }\n");
    return 1;
}

/* Prelude of the generated file: lane helpers with x86 semantics. */
static const char simd_prelude[] =
    "typedef uint8_t u8u __attribute__((aligned(1), may_alias)); typedef uint16_t u16u __attribute__((aligned(1), may_alias));\n"
    "typedef uint32_t u32u __attribute__((aligned(1), may_alias)); typedef uint64_t u64u __attribute__((aligned(1), may_alias));\n"
    "#ifdef RT_FAST_DISPATCH\n"
    "typedef void (*RtFn)(Ctx *); extern uint64_t g_ib, g_isize; extern uint64_t rt_hkey[]; extern RtFn rt_hfn[];\n"
    "#ifdef LIFT_FIXED_IB /* the image is always mapped there (native_main checks): a constant, not a global load after every call */\n"
    "#define g_ib ((uint64_t)LIFT_FIXED_IB)\n"
    "#endif\n"
    "static inline void rt_dispatch_fast(Ctx *c, uint64_t t) { const uint64_t o = t - g_ib;\n"
    "    if (o < g_isize) { const uint32_t s = (uint32_t)((o * 0x9E3779B97F4A7C15ull) >> 46); const RtFn f = rt_hfn[s]; if (f && rt_hkey[s] == o) { f(c); return; } }\n"
    "    rt_dispatch(c, t); }\n"
    "#define RT_DISPATCH(t) (SYNC_OUT, rt_dispatch_fast(c, (t)), SYNC_IN_CALL)\n"
    "#else\n"
    "#define RT_DISPATCH(t) (SYNC_OUT, rt_dispatch(c, (t)), SYNC_IN_CALL)\n"
    "#endif\n"
    "#define RT_TRAP(t) (SYNC_OUT_FULL, rt_trap(c, (t)))\n"
    "#define RT_CPUID() (SYNC_OUT_FULL, rt_cpuid(c), SYNC_IN)\n"
    "#define HOOK_CALL(f) (SYNC_OUT_FULL, f(c), SYNC_IN)\n"
    "#define HOOK_BRANCH(f) ({ SYNC_OUT_FULL; int _hr = f(c); SYNC_IN; _hr; })\n"
    "#include <math.h>\n#include <string.h>\n"
    "static inline float F(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }\n"
    "static inline uint32_t U(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }\n"
    "/* x86 picks the NaN of the first operand (quieted) unless only the second is a NaN; ARM\n"
    " * returns a NaN by its own rules: do it by hand. */\n"
    "static inline uint32_t XNAN(uint32_t a, uint32_t b) {\n"
    "    int an = (a & 0x7fffffffu) > 0x7f800000u, bn = (b & 0x7fffffffu) > 0x7f800000u;\n"
    "    return (an ? a : b) | 0x00400000u;\n"
    "}\n"
    "/* a NaN created by an invalid operation (inf - inf, 0 * inf, sqrt(-1)) is x86's \"real\n"
    " * indefinite\" 0xffc00000; ARM's default NaN is 0x7fc00000 */\n"
    "static inline uint32_t XDEF(uint32_t r) { return (r & 0x7fffffffu) > 0x7f800000u ? 0xffc00000u : r; }\n"
    "/* + - * / give a NaN whenever an input is one or the operation is invalid: only a NaN result takes the slow path */\n"
    "static inline uint32_t XOPNAN(uint32_t a, uint32_t b) { return (((a & 0x7fffffffu) > 0x7f800000u) || ((b & 0x7fffffffu) > 0x7f800000u)) ? XNAN(a, b) : 0xffc00000u; }\n"
    "#define XOP(a, b, op) ({ uint32_t _a = (a), _b = (b), _o; float _r = F(_a) op F(_b); if (__builtin_expect(_r != _r, 0)) { __asm__ volatile(\"\"); _o = XOPNAN(_a, _b); } else _o = U(_r); _o; })\n"
    "typedef float XF4 __attribute__((ext_vector_type(4))); typedef int XI4 __attribute__((ext_vector_type(4))); typedef uint32_t XU4 __attribute__((ext_vector_type(4)));\n"
    "#define XOPV4(r, a, b, op) do { XF4 _va, _vb, _vr; memcpy(&_va, (a), 16); memcpy(&_vb, (b), 16); _vr = _va op _vb;\\\n"
    "    const float _mx = __builtin_reduce_maximum(_vr); /* fmaxv: a NaN in any lane gives a NaN */\\\n"
    "    if (__builtin_expect(_mx != _mx, 0)) { for (int _i = 0; _i < 4; ++_i) (r)[_i] = XOP((a)[_i], (b)[_i], op); }\\\n"
    "    else memcpy((r), &_vr, 16); } while (0)\n"
    "static inline uint32_t XSQRT(uint32_t a) { return (a & 0x7fffffffu) > 0x7f800000u ? (a | 0x00400000u) : XDEF(U(sqrtf(F(a)))); }\n"
    "/* maxps/minps: the second operand when either is a NaN or both are zero */\n"
    "static inline uint32_t XMAX(uint32_t a, uint32_t b) { return F(a) > F(b) ? a : b; }\n"
    "static inline uint32_t XMIN(uint32_t a, uint32_t b) { return F(a) < F(b) ? a : b; }\n"
    "static inline int XCMP(uint32_t ua, uint32_t ub, int p) {\n"
    "    float a = F(ua), b = F(ub); int un = a != a || b != b;\n"
    "    switch (p) { case 0: return !un && a == b; case 1: return !un && a < b; case 2: return !un && a <= b;\n"
    "    case 3: return un; case 4: return un || a != b; case 5: return un || !(a < b); case 6: return un || !(a <= b);\n"
    "    default: return !un; }\n"
    "}\n"
    "/* cvttss2si: out of range and NaN give the \"integer indefinite\" value */\n"
    "static inline int32_t XCVTT32(float f) { return (f != f || f >= 2147483648.0f || f < -2147483648.0f) ? INT32_MIN : (int32_t)f; }\n"
    "static inline double FD(uint64_t v) { double d; memcpy(&d, &v, 8); return d; }\n"
    "static inline uint64_t UD(double d) { uint64_t v; memcpy(&v, &d, 8); return v; }\n"
    "#define DNAN(v) (((v) & 0x7fffffffffffffffull) > 0x7ff0000000000000ull)\n"
    "static inline uint64_t XNAND(uint64_t a, uint64_t b) { return (DNAN(a) ? a : b) | 0x0008000000000000ull; }\n"
    "static inline uint64_t XDEFD(uint64_t r) { return DNAN(r) ? 0xfff8000000000000ull : r; }\n"
    "static inline uint64_t XOPDNAN(uint64_t a, uint64_t b) { return (DNAN(a) || DNAN(b)) ? XNAND(a, b) : 0xfff8000000000000ull; }\n"
    "#define XOPD(a, b, op) ({ uint64_t _a = (a), _b = (b), _o; double _r = FD(_a) op FD(_b); if (__builtin_expect(_r != _r, 0)) { __asm__ volatile(\"\"); _o = XOPDNAN(_a, _b); } else _o = UD(_r); _o; })\n"
    "static inline uint32_t XD2F(uint64_t a) { return DNAN(a) ? (uint32_t)((a >> 32) & 0x80000000u) | 0x7fc00000u | (uint32_t)((a >> 29) & 0x3fffffu) : U((float)FD(a)); }\n"
    "static inline uint64_t XF2D(uint32_t a) { return ((a & 0x7fffffffu) > 0x7f800000u) ? ((uint64_t)(a & 0x80000000u) << 32) | 0x7ff8000000000000ull | ((uint64_t)(a & 0x3fffffu) << 29) : UD((double)F(a)); }\n"
    "#define XRND(a, fn) ({ uint32_t _a = (a); ((_a & 0x7fffffffu) > 0x7f800000u) ? (_a | 0x00400000u) : U(fn(F(_a))); })\n"
    "/* rsqrtps/rcpps as Rosetta 2 computes them (tables by exhaustive test, out/approx/gen.c) */\n"
    "static const uint32_t XRSQRT_T[2048] = {0x3f34f800u,0x3f34e000u,0x3f34d000u,0x3f34b800u,0x3f34a000u,0x3f348800u,0x3f347000u,0x3f346000u,0x3f344800u,0x3f343000u,0x3f341800u,0x3f340000u,0x3f33f000u,0x3f33d800u,0x3f33c000u,0x3f33a800u,0x3f339800u,0x3f338000u,0x3f336800u,0x3f335000u,0x3f333800u,0x3f332800u,0x3f331000u,0x3f32f800u,0x3f32e800u,0x3f32d000u,0x3f32b800u,0x3f32a000u,0x3f329000u,0x3f327800u,0x3f326000u,0x3f325000u,0x3f323800u,0x3f322000u,0x3f320800u,0x3f31f800u,0x3f31e000u,0x3f31c800u,0x3f31b800u,0x3f31a000u,0x3f318800u,0x3f317800u,0x3f316000u,0x3f314800u,0x3f313800u,0x3f312000u,0x3f310800u,0x3f30f800u,0x3f30e000u,0x3f30c800u,0x3f30b800u,0x3f30a000u,0x3f309000u,0x3f307800u,0x3f306000u,0x3f305000u,0x3f303800u,0x3f302800u,0x3f301000u,0x3f2ff800u,0x3f2fe800u,0x3f2fd000u,0x3f2fc000u,0x3f2fa800u,0x3f2f9000u,0x3f2f8000u,0x3f2f6800u,0x3f2f5800u,0x3f2f4000u,0x3f2f3000u,0x3f2f1800u,0x3f2f0000u,0x3f2ef000u,0x3f2ed800u,0x3f2ec800u,0x3f2eb000u,0x3f2ea000u,0x3f2e8800u,0x3f2e7800u,0x3f2e6000u,0x3f2e5000u,0x3f2e3800u,0x3f2e2000u,0x3f2e1000u,0x3f2df800u,0x3f2de800u,0x3f2dd000u,0x3f2dc000u,0x3f2da800u,0x3f2d9800u,0x3f2d8000u,0x3f2d7000u,0x3f2d5800u,0x3f2d4800u,0x3f2d3800u,0x3f2d2000u,0x3f2d1000u,0x3f2cf800u,0x3f2ce800u,0x3f2cd000u,0x3f2cc000u,0x3f2ca800u,0x3f2c9800u,0x3f2c8000u,0x3f2c7000u,0x3f2c5800u,0x3f2c4800u,0x3f2c3800u,0x3f2c2000u,0x3f2c1000u,0x3f2bf800u,0x3f2be800u,0x3f2bd000u,0x3f2bc000u,0x3f2bb000u,0x3f2b9800u,0x3f2b8800u,0x3f2b7000u,0x3f2b6000u,0x3f2b5000u,0x3f2b3800u,0x3f2b2800u,0x3f2b1000u,0x3f2b0000u,0x3f2af000u,0x3f2ad800u,0x3f2ac800u,0x3f2ab800u,0x3f2aa000u,0x3f2a9000u,0x3f2a7800u,0x3f2a6800u,0x3f2a5800u,0x3f2a4000u,0x3f2a3000u,0x3f2a2000u,0x3f2a0800u,0x3f29f800u,0x3f29e800u,0x3f29d000u,0x3f29c000u,0x3f29b000u,0x3f299800u,0x3f298800u,0x3f297800u,0x3f296000u,0x3f295000u,0x3f294000u,0x3f292800u,0x3f291800u,0x3f290800u,0x3f28f000u,0x3f28e000u,0x3f28d000u,0x3f28c000u,0x3f28a800u,0x3f289800u,0x3f288800u,0x3f287000u,0x3f286000u,0x3f285000u,0x3f284000u,0x3f282800u,0x3f281800u,0x3f280800u,0x3f27f800u,0x3f27e000u,0x3f27d000u,0x3f27c000u,0x3f27b000u,0x3f279800u,0x3f278800u,0x3f277800u,0x3f276800u,0x3f275000u,0x3f274000u,0x3f273000u,0x3f272000u,0x3f270800u,0x3f26f800u,0x3f26e800u,0x3f26d800u,0x3f26c800u,0x3f26b000u,0x3f26a000u,0x3f269000u,0x3f268000u,0x3f267000u,0x3f265800u,0x3f264800u,0x3f263800u,0x3f262800u,0x3f261800u,0x3f260000u,0x3f25f000u,0x3f25e000u,0x3f25d000u,0x3f25c000u,0x3f25b000u,0x3f259800u,0x3f258800u,0x3f257800u,0x3f256800u,0x3f255800u,0x3f254800u,0x3f253000u,0x3f252000u,0x3f251000u,0x3f250000u,0x3f24f000u,0x3f24e000u,0x3f24d000u,0x3f24b800u,0x3f24a800u,0x3f249800u,0x3f248800u,0x3f247800u,0x3f246800u,0x3f245800u,0x3f244800u,0x3f243000u,0x3f242000u,0x3f241000u,0x3f240000u,0x3f23f000u,0x3f23e000u,0x3f23d000u,0x3f23c000u,0x3f23b000u,0x3f23a000u,0x3f238800u,0x3f237800u,0x3f236800u,0x3f235800u,0x3f234800u,0x3f233800u,0x3f232800u,0x3f231800u,0x3f230800u,0x3f22f800u,0x3f22e800u,0x3f22d800u,0x3f22c800u,0x3f22b800u,0x3f22a800u,0x3f229000u,0x3f228000u,0x3f227000u,0x3f226000u,0x3f225000u,0x3f224000u,0x3f223000u,0x3f222000u,0x3f221000u,0x3f220000u,0x3f21f000u,0x3f21e000u,0x3f21d000u,0x3f21c000u,0x3f21b000u,0x3f21a000u,0x3f219000u,0x3f218000u,0x3f217000u,0x3f216000u,0x3f215000u,0x3f214000u,0x3f213000u,0x3f212000u,0x3f211000u,0x3f210000u,0x3f20f000u,0x3f20e000u,0x3f20d000u,0x3f20c000u,0x3f20b000u,0x3f20a000u,0x3f209000u,0x3f208000u,0x3f207000u,0x3f206000u,0x3f205000u,0x3f204000u,0x3f203000u,0x3f202000u,0x3f201000u,0x3f200000u,0x3f1ff000u,0x3f1fe800u,0x3f1fd800u,0x3f1fc800u,0x3f1fb800u,0x3f1fa800u,0x3f1f9800u,0x3f1f8800u,0x3f1f7800u,0x3f1f6800u,0x3f1f5800u,0x3f1f4800u,0x3f1f3800u,0x3f1f2800u,0x3f1f1800u,0x3f1f0800u,0x3f1f0000u,0x3f1ef000u,0x3f1ee000u,0x3f1ed000u,0x3f1ec000u,0x3f1eb000u,0x3f1ea000u,0x3f1e9000u,0x3f1e8000u,0x3f1e7000u,0x3f1e6000u,0x3f1e5800u,0x3f1e4800u,0x3f1e3800u,0x3f1e2800u,0x3f1e1800u,0x3f1e0800u,0x3f1df800u,0x3f1de800u,0x3f1de000u,0x3f1dd000u,0x3f1dc000u,0x3f1db000u,0x3f1da000u,0x3f1d9000u,0x3f1d8000u,0x3f1d7000u,0x3f1d6800u,0x3f1d5800u,0x3f1d4800u,0x3f1d3800u,0x3f1d2800u,0x3f1d1800u,0x3f1d0800u,0x3f1d0000u,0x3f1cf000u,0x3f1ce000u,0x3f1cd000u,0x3f1cc000u,0x3f1cb000u,0x3f1ca800u,0x3f1c9800u,0x3f1c8800u,0x3f1c7800u,0x3f1c6800u,0x3f1c5800u,0x3f1c5000u,0x3f1c4000u,0x3f1c3000u,0x3f1c2000u,0x3f1c1000u,0x3f1c0800u,0x3f1bf800u,0x3f1be800u,0x3f1bd800u,0x3f1bc800u,0x3f1bc000u,0x3f1bb000u,0x3f1ba000u,0x3f1b9000u,0x3f1b8000u,0x3f1b7800u,0x3f1b6800u,0x3f1b5800u,0x3f1b4800u,0x3f1b3800u,0x3f1b3000u,0x3f1b2000u,0x3f1b1000u,0x3f1b0000u,0x3f1af000u,0x3f1ae800u,0x3f1ad800u,0x3f1ac800u,0x3f1ab800u,0x3f1ab000u,0x3f1aa000u,0x3f1a9000u,0x3f1a8000u,0x3f1a7800u,0x3f1a6800u,0x3f1a5800u,0x3f1a4800u,0x3f1a4000u,0x3f1a3000u,0x3f1a2000u,0x3f1a1000u,0x3f1a0800u,0x3f19f800u,0x3f19e800u,0x3f19d800u,0x3f19d000u,0x3f19c000u,0x3f19b000u,0x3f19a000u,0x3f199800u,0x3f198800u,0x3f197800u,0x3f197000u,0x3f196000u,0x3f195000u,0x3f194000u,0x3f193800u,0x3f192800u,0x3f191800u,0x3f191000u,0x3f190000u,0x3f18f000u,0x3f18e000u,0x3f18d800u,0x3f18c800u,0x3f18b800u,0x3f18b000u,0x3f18a000u,0x3f189000u,0x3f188800u,0x3f187800u,0x3f186800u,0x3f185800u,0x3f185000u,0x3f184000u,0x3f183000u,0x3f182800u,0x3f181800u,0x3f180800u,0x3f180000u,0x3f17f000u,0x3f17e000u,0x3f17d800u,0x3f17c800u,0x3f17b800u,0x3f17b000u,0x3f17a000u,0x3f179000u,0x3f178800u,0x3f177800u,0x3f176800u,0x3f176000u,0x3f175000u,0x3f174000u,0x3f173800u,0x3f172800u,0x3f171800u,0x3f171000u,0x3f170000u,0x3f16f800u,0x3f16e800u,0x3f16d800u,0x3f16d000u,0x3f16c000u,0x3f16b000u,0x3f16a800u,0x3f169800u,0x3f168800u,0x3f168000u,0x3f167000u,0x3f166800u,0x3f165800u,0x3f164800u,0x3f164000u,0x3f163000u,0x3f162800u,0x3f161800u,0x3f160800u,0x3f160000u,0x3f15f000u,0x3f15e000u,0x3f15d800u,0x3f15c800u,0x3f15c000u,0x3f15b000u,0x3f15a000u,0x3f159800u,0x3f158800u,0x3f158000u,0x3f157000u,0x3f156000u,0x3f155800u,0x3f154800u,0x3f154000u,0x3f153000u,0x3f152800u,0x3f151800u,0x3f150800u,0x3f150000u,0x3f14f000u,0x3f14e800u,0x3f14d800u,0x3f14d000u,0x3f14c000u,0x3f14b000u,0x3f14a800u,0x3f149800u,0x3f149000u,0x3f148000u,0x3f147800u,0x3f146800u,0x3f145800u,0x3f145000u,0x3f144000u,0x3f143800u,0x3f142800u,0x3f142000u,0x3f141000u,0x3f140800u,0x3f13f800u,0x3f13f000u,0x3f13e000u,0x3f13d000u,0x3f13c800u,0x3f13b800u,0x3f13b000u,0x3f13a000u,0x3f139800u,0x3f138800u,0x3f138000u,0x3f137000u,0x3f136800u,0x3f135800u,0x3f135000u,0x3f134000u,0x3f133800u,0x3f132800u,0x3f131800u,0x3f131000u,0x3f130000u,0x3f12f800u,0x3f12e800u,0x3f12e000u,0x3f12d000u,0x3f12c800u,0x3f12b800u,0x3f12b000u,0x3f12a000u,0x3f129800u,0x3f128800u,0x3f128000u,0x3f127000u,0x3f126800u,0x3f125800u,0x3f125000u,0x3f124000u,0x3f123800u,0x3f122800u,0x3f122000u,0x3f121000u,0x3f120800u,0x3f11f800u,0x3f11f000u,0x3f11e800u,0x3f11d800u,0x3f11d000u,0x3f11c000u,0x3f11b800u,0x3f11a800u,0x3f11a000u,0x3f119000u,0x3f118800u,0x3f117800u,0x3f117000u,0x3f116000u,0x3f115800u,0x3f114800u,0x3f114000u,0x3f113000u,0x3f112800u,0x3f112000u,0x3f111000u,0x3f110800u,0x3f10f800u,0x3f10f000u,0x3f10e000u,0x3f10d800u,0x3f10c800u,0x3f10c000u,0x3f10b000u,0x3f10a800u,0x3f10a000u,0x3f109000u,0x3f108800u,0x3f107800u,0x3f107000u,0x3f106000u,0x3f105800u,0x3f105000u,0x3f104000u,0x3f103800u,0x3f102800u,0x3f102000u,0x3f101000u,0x3f100800u,0x3f100000u,0x3f0ff000u,0x3f0fe800u,0x3f0fd800u,0x3f0fd000u,0x3f0fc000u,0x3f0fb800u,0x3f0fb000u,0x3f0fa000u,0x3f0f9800u,0x3f0f8800u,0x3f0f8000u,0x3f0f7800u,0x3f0f6800u,0x3f0f6000u,0x3f0f5000u,0x3f0f4800u,0x3f0f4000u,0x3f0f3000u,0x3f0f2800u,0x3f0f1800u,0x3f0f1000u,0x3f0f0800u,0x3f0ef800u,0x3f0ef000u,0x3f0ee000u,0x3f0ed800u,0x3f0ed000u,0x3f0ec000u,0x3f0eb800u,0x3f0ea800u,0x3f0ea000u,0x3f0e9800u,0x3f0e8800u,0x3f0e8000u,0x3f0e7800u,0x3f0e6800u,0x3f0e6000u,0x3f0e5000u,0x3f0e4800u,0x3f0e4000u,0x3f0e3000u,0x3f0e2800u,0x3f0e2000u,0x3f0e1000u,0x3f0e0800u,0x3f0df800u,0x3f0df000u,0x3f0de800u,0x3f0dd800u,0x3f0dd000u,0x3f0dc800u,0x3f0db800u,0x3f0db000u,0x3f0da800u,0x3f0d9800u,0x3f0d9000u,0x3f0d8000u,0x3f0d7800u,0x3f0d7000u,0x3f0d6000u,0x3f0d5800u,0x3f0d5000u,0x3f0d4000u,0x3f0d3800u,0x3f0d3000u,0x3f0d2000u,0x3f0d1800u,0x3f0d1000u,0x3f0d0000u,0x3f0cf800u,0x3f0cf000u,0x3f0ce000u,0x3f0cd800u,0x3f0cd000u,0x3f0cc000u,0x3f0cb800u,0x3f0cb000u,0x3f0ca000u,0x3f0c9800u,0x3f0c9000u,0x3f0c8000u,0x3f0c7800u,0x3f0c7000u,0x3f0c6000u,0x3f0c5800u,0x3f0c5000u,0x3f0c4000u,0x3f0c3800u,0x3f0c3000u,0x3f0c2800u,0x3f0c1800u,0x3f0c1000u,0x3f0c0800u,0x3f0bf800u,0x3f0bf000u,0x3f0be800u,0x3f0bd800u,0x3f0bd000u,0x3f0bc800u,0x3f0bb800u,0x3f0bb000u,0x3f0ba800u,0x3f0ba000u,0x3f0b9000u,0x3f0b8800u,0x3f0b8000u,0x3f0b7000u,0x3f0b6800u,0x3f0b6000u,0x3f0b5800u,0x3f0b4800u,0x3f0b4000u,0x3f0b3800u,0x3f0b2800u,0x3f0b2000u,0x3f0b1800u,0x3f0b1000u,0x3f0b0000u,0x3f0af800u,0x3f0af000u,0x3f0ae000u,0x3f0ad800u,0x3f0ad000u,0x3f0ac800u,0x3f0ab800u,0x3f0ab000u,0x3f0aa800u,0x3f0a9800u,0x3f0a9000u,0x3f0a8800u,0x3f0a8000u,0x3f0a7000u,0x3f0a6800u,0x3f0a6000u,0x3f0a5800u,0x3f0a4800u,0x3f0a4000u,0x3f0a3800u,0x3f0a3000u,0x3f0a2000u,0x3f0a1800u,0x3f0a1000u,0x3f0a0800u,0x3f09f800u,0x3f09f000u,0x3f09e800u,0x3f09e000u,0x3f09d000u,0x3f09c800u,0x3f09c000u,0x3f09b800u,0x3f09a800u,0x3f09a000u,0x3f099800u,0x3f099000u,0x3f098000u,0x3f097800u,0x3f097000u,0x3f096800u,0x3f095800u,0x3f095000u,0x3f094800u,0x3f094000u,0x3f093000u,0x3f092800u,0x3f092000u,0x3f091800u,0x3f091000u,0x3f090000u,0x3f08f800u,0x3f08f000u,0x3f08e800u,0x3f08d800u,0x3f08d000u,0x3f08c800u,0x3f08c000u,0x3f08b800u,0x3f08a800u,0x3f08a000u,0x3f089800u,0x3f089000u,0x3f088000u,0x3f087800u,0x3f087000u,0x3f086800u,0x3f086000u,0x3f085000u,0x3f084800u,0x3f084000u,0x3f083800u,0x3f083000u,0x3f082000u,0x3f081800u,0x3f081000u,0x3f080800u,0x3f080000u,0x3f07f000u,0x3f07e800u,0x3f07e000u,0x3f07d800u,0x3f07d000u,0x3f07c000u,0x3f07b800u,0x3f07b000u,0x3f07a800u,0x3f07a000u,0x3f079000u,0x3f078800u,0x3f078000u,0x3f077800u,0x3f077000u,0x3f076800u,0x3f075800u,0x3f075000u,0x3f074800u,0x3f074000u,0x3f073800u,0x3f072800u,0x3f072000u,0x3f071800u,0x3f071000u,0x3f070800u,0x3f070000u,0x3f06f000u,0x3f06e800u,0x3f06e000u,0x3f06d800u,0x3f06d000u,0x3f06c800u,0x3f06b800u,0x3f06b000u,0x3f06a800u,0x3f06a000u,0x3f069800u,0x3f069000u,0x3f068000u,0x3f067800u,0x3f067000u,0x3f066800u,0x3f066000u,0x3f065800u,0x3f064800u,0x3f064000u,0x3f063800u,0x3f063000u,0x3f062800u,0x3f062000u,0x3f061800u,0x3f060800u,0x3f060000u,0x3f05f800u,0x3f05f000u,0x3f05e800u,0x3f05e000u,0x3f05d800u,0x3f05c800u,0x3f05c000u,0x3f05b800u,0x3f05b000u,0x3f05a800u,0x3f05a000u,0x3f059800u,0x3f058800u,0x3f058000u,0x3f057800u,0x3f057000u,0x3f056800u,0x3f056000u,0x3f055800u,0x3f054800u,0x3f054000u,0x3f053800u,0x3f053000u,0x3f052800u,0x3f052000u,0x3f051800u,0x3f051000u,0x3f050000u,0x3f04f800u,0x3f04f000u,0x3f04e800u,0x3f04e000u,0x3f04d800u,0x3f04d000u,0x3f04c800u,0x3f04c000u,0x3f04b000u,0x3f04a800u,0x3f04a000u,0x3f049800u,0x3f049000u,0x3f048800u,0x3f048000u,0x3f047800u,0x3f047000u,0x3f046000u,0x3f045800u,0x3f045000u,0x3f044800u,0x3f044000u,0x3f043800u,0x3f043000u,0x3f042800u,0x3f042000u,0x3f041000u,0x3f040800u,0x3f040000u,0x3f03f800u,0x3f03f000u,0x3f03e800u,0x3f03e000u,0x3f03d800u,0x3f03d000u,0x3f03c800u,0x3f03c000u,0x3f03b000u,0x3f03a800u,0x3f03a000u,0x3f039800u,0x3f039000u,0x3f038800u,0x3f038000u,0x3f037800u,0x3f037000u,0x3f036800u,0x3f036000u,0x3f035800u,0x3f034800u,0x3f034000u,0x3f033800u,0x3f033000u,0x3f032800u,0x3f032000u,0x3f031800u,0x3f031000u,0x3f030800u,0x3f030000u,0x3f02f800u,0x3f02f000u,0x3f02e800u,0x3f02d800u,0x3f02d000u,0x3f02c800u,0x3f02c000u,0x3f02b800u,0x3f02b000u,0x3f02a800u,0x3f02a000u,0x3f029800u,0x3f029000u,0x3f028800u,0x3f028000u,0x3f027800u,0x3f027000u,0x3f026800u,0x3f026000u,0x3f025000u,0x3f024800u,0x3f024000u,0x3f023800u,0x3f023000u,0x3f022800u,0x3f022000u,0x3f021800u,0x3f021000u,0x3f020800u,0x3f020000u,0x3f01f800u,0x3f01f000u,0x3f01e800u,0x3f01e000u,0x3f01d800u,0x3f01d000u,0x3f01c800u,0x3f01c000u,0x3f01b800u,0x3f01b000u,0x3f01a000u,0x3f019800u,0x3f019000u,0x3f018800u,0x3f018000u,0x3f017800u,0x3f017000u,0x3f016800u,0x3f016000u,0x3f015800u,0x3f015000u,0x3f014800u,0x3f014000u,0x3f013800u,0x3f013000u,0x3f012800u,0x3f012000u,0x3f011800u,0x3f011000u,0x3f010800u,0x3f010000u,0x3f00f800u,0x3f00f000u,0x3f00e800u,0x3f00e000u,0x3f00d800u,0x3f00d000u,0x3f00c800u,0x3f00c000u,0x3f00b800u,0x3f00b000u,0x3f00a800u,0x3f00a000u,0x3f009800u,0x3f009000u,0x3f008800u,0x3f008000u,0x3f007800u,0x3f007000u,0x3f006800u,0x3f006000u,0x3f005800u,0x3f005000u,0x3f004800u,0x3f004000u,0x3f003800u,0x3f003000u,0x3f002800u,0x3f002000u,0x3f001800u,0x3f001000u,0x3f000800u,0x3f7ff000u,0x3f7fd000u,0x3f7fb000u,0x3f7f9000u,0x3f7f7000u,0x3f7f5000u,0x3f7f3000u,0x3f7f1000u,0x3f7ef000u,0x3f7ed000u,0x3f7eb000u,0x3f7e9000u,0x3f7e7000u,0x3f7e5800u,0x3f7e3800u,0x3f7e1800u,0x3f7df800u,0x3f7dd800u,0x3f7db800u,0x3f7d9800u,0x3f7d7800u,0x3f7d5800u,0x3f7d3800u,0x3f7d2000u,0x3f7d0000u,0x3f7ce000u,0x3f7cc000u,0x3f7ca000u,0x3f7c8000u,0x3f7c6000u,0x3f7c4800u,0x3f7c2800u,0x3f7c0800u,0x3f7be800u,0x3f7bc800u,0x3f7bb000u,0x3f7b9000u,0x3f7b7000u,0x3f7b5000u,0x3f7b3000u,0x3f7b1800u,0x3f7af800u,0x3f7ad800u,0x3f7ab800u,0x3f7aa000u,0x3f7a8000u,0x3f7a6000u,0x3f7a4000u,0x3f7a2800u,0x3f7a0800u,0x3f79e800u,0x3f79c800u,0x3f79b000u,0x3f799000u,0x3f797000u,0x3f795800u,0x3f793800u,0x3f791800u,0x3f790000u,0x3f78e000u,0x3f78c000u,0x3f78a800u,0x3f788800u,0x3f786800u,0x3f785000u,0x3f783000u,0x3f781000u,0x3f77f800u,0x3f77d800u,0x3f77b800u,0x3f77a000u,0x3f778000u,0x3f776800u,0x3f774800u,0x3f772800u,0x3f771000u,0x3f76f000u,0x3f76d800u,0x3f76b800u,0x3f769800u,0x3f768000u,0x3f766000u,0x3f764800u,0x3f762800u,0x3f761000u,0x3f75f000u,0x3f75d000u,0x3f75b800u,0x3f759800u,0x3f758000u,0x3f756000u,0x3f754800u,0x3f752800u,0x3f751000u,0x3f74f000u,0x3f74d800u,0x3f74b800u,0x3f74a000u,0x3f748000u,0x3f746800u,0x3f744800u,0x3f743000u,0x3f741000u,0x3f73f800u,0x3f73d800u,0x3f73c000u,0x3f73a800u,0x3f738800u,0x3f737000u,0x3f735000u,0x3f733800u,0x3f731800u,0x3f730000u,0x3f72e800u,0x3f72c800u,0x3f72b000u,0x3f729000u,0x3f727800u,0x3f726000u,0x3f724000u,0x3f722800u,0x3f720800u,0x3f71f000u,0x3f71d800u,0x3f71b800u,0x3f71a000u,0x3f718800u,0x3f716800u,0x3f715000u,0x3f713000u,0x3f711800u,0x3f710000u,0x3f70e000u,0x3f70c800u,0x3f70b000u,0x3f709000u,0x3f707800u,0x3f706000u,0x3f704800u,0x3f702800u,0x3f701000u,0x3f6ff800u,0x3f6fd800u,0x3f6fc000u,0x3f6fa800u,0x3f6f8800u,0x3f6f7000u,0x3f6f5800u,0x3f6f4000u,0x3f6f2000u,0x3f6f0800u,0x3f6ef000u,0x3f6ed800u,0x3f6eb800u,0x3f6ea000u,0x3f6e8800u,0x3f6e7000u,0x3f6e5000u,0x3f6e3800u,0x3f6e2000u,0x3f6e0800u,0x3f6df000u,0x3f6dd000u,0x3f6db800u,0x3f6da000u,0x3f6d8800u,0x3f6d7000u,0x3f6d5000u,0x3f6d3800u,0x3f6d2000u,0x3f6d0800u,0x3f6cf000u,0x3f6cd800u,0x3f6cb800u,0x3f6ca000u,0x3f6c8800u,0x3f6c7000u,0x3f6c5800u,0x3f6c4000u,0x3f6c2000u,0x3f6c0800u,0x3f6bf000u,0x3f6bd800u,0x3f6bc000u,0x3f6ba800u,0x3f6b9000u,0x3f6b7800u,0x3f6b5800u,0x3f6b4000u,0x3f6b2800u,0x3f6b1000u,0x3f6af800u,0x3f6ae000u,0x3f6ac800u,0x3f6ab000u,0x3f6a9800u,0x3f6a8000u,0x3f6a6800u,0x3f6a4800u,0x3f6a3000u,0x3f6a1800u,0x3f6a0000u,0x3f69e800u,0x3f69d000u,0x3f69b800u,0x3f69a000u,0x3f698800u,0x3f697000u,0x3f695800u,0x3f694000u,0x3f692800u,0x3f691000u,0x3f68f800u,0x3f68e000u,0x3f68c800u,0x3f68b000u,0x3f689800u,0x3f688000u,0x3f686800u,0x3f685000u,0x3f683800u,0x3f682000u,0x3f680800u,0x3f67f000u,0x3f67d800u,0x3f67c000u,0x3f67a800u,0x3f679000u,0x3f677800u,0x3f676000u,0x3f674800u,0x3f673000u,0x3f671800u,0x3f670000u,0x3f66e800u,0x3f66d800u,0x3f66c000u,0x3f66a800u,0x3f669000u,0x3f667800u,0x3f666000u,0x3f664800u,0x3f663000u,0x3f661800u,0x3f660000u,0x3f65e800u,0x3f65d000u,0x3f65c000u,0x3f65a800u,0x3f659000u,0x3f657800u,0x3f656000u,0x3f654800u,0x3f653000u,0x3f651800u,0x3f650800u,0x3f64f000u,0x3f64d800u,0x3f64c000u,0x3f64a800u,0x3f649000u,0x3f647800u,0x3f646800u,0x3f645000u,0x3f643800u,0x3f642000u,0x3f640800u,0x3f63f000u,0x3f63e000u,0x3f63c800u,0x3f63b000u,0x3f639800u,0x3f638000u,0x3f637000u,0x3f635800u,0x3f634000u,0x3f632800u,0x3f631000u,0x3f630000u,0x3f62e800u,0x3f62d000u,0x3f62b800u,0x3f62a000u,0x3f629000u,0x3f627800u,0x3f626000u,0x3f624800u,0x3f623800u,0x3f622000u,0x3f620800u,0x3f61f000u,0x3f61e000u,0x3f61c800u,0x3f61b000u,0x3f619800u,0x3f618800u,0x3f617000u,0x3f615800u,0x3f614000u,0x3f613000u,0x3f611800u,0x3f610000u,0x3f60f000u,0x3f60d800u,0x3f60c000u,0x3f60a800u,0x3f609800u,0x3f608000u,0x3f606800u,0x3f605800u,0x3f604000u,0x3f602800u,0x3f601800u,0x3f600000u,0x3f5fe800u,0x3f5fd800u,0x3f5fc000u,0x3f5fa800u,0x3f5f9800u,0x3f5f8000u,0x3f5f6800u,0x3f5f5800u,0x3f5f4000u,0x3f5f2800u,0x3f5f1800u,0x3f5f0000u,0x3f5ee800u,0x3f5ed800u,0x3f5ec000u,0x3f5ea800u,0x3f5e9800u,0x3f5e8000u,0x3f5e7000u,0x3f5e5800u,0x3f5e4000u,0x3f5e3000u,0x3f5e1800u,0x3f5e0000u,0x3f5df000u,0x3f5dd800u,0x3f5dc800u,0x3f5db000u,0x3f5d9800u,0x3f5d8800u,0x3f5d7000u,0x3f5d6000u,0x3f5d4800u,0x3f5d3800u,0x3f5d2000u,0x3f5d0800u,0x3f5cf800u,0x3f5ce000u,0x3f5cd000u,0x3f5cb800u,0x3f5ca800u,0x3f5c9000u,0x3f5c7800u,0x3f5c6800u,0x3f5c5000u,0x3f5c4000u,0x3f5c2800u,0x3f5c1800u,0x3f5c0000u,0x3f5bf000u,0x3f5bd800u,0x3f5bc800u,0x3f5bb000u,0x3f5b9800u,0x3f5b8800u,0x3f5b7000u,0x3f5b6000u,0x3f5b4800u,0x3f5b3800u,0x3f5b2000u,0x3f5b1000u,0x3f5af800u,0x3f5ae800u,0x3f5ad000u,0x3f5ac000u,0x3f5aa800u,0x3f5a9800u,0x3f5a8000u,0x3f5a7000u,0x3f5a5800u,0x3f5a4800u,0x3f5a3000u,0x3f5a2000u,0x3f5a0800u,0x3f59f800u,0x3f59e800u,0x3f59d000u,0x3f59c000u,0x3f59a800u,0x3f599800u,0x3f598000u,0x3f597000u,0x3f595800u,0x3f594800u,0x3f593000u,0x3f592000u,0x3f591000u,0x3f58f800u,0x3f58e800u,0x3f58d000u,0x3f58c000u,0x3f58a800u,0x3f589800u,0x3f588800u,0x3f587000u,0x3f586000u,0x3f584800u,0x3f583800u,0x3f582800u,0x3f581000u,0x3f580000u,0x3f57e800u,0x3f57d800u,0x3f57c800u,0x3f57b000u,0x3f57a000u,0x3f578800u,0x3f577800u,0x3f576800u,0x3f575000u,0x3f574000u,0x3f572800u,0x3f571800u,0x3f570800u,0x3f56f000u,0x3f56e000u,0x3f56d000u,0x3f56b800u,0x3f56a800u,0x3f569800u,0x3f568000u,0x3f567000u,0x3f565800u,0x3f564800u,0x3f563800u,0x3f562000u,0x3f561000u,0x3f560000u,0x3f55e800u,0x3f55d800u,0x3f55c800u,0x3f55b000u,0x3f55a000u,0x3f559000u,0x3f557800u,0x3f556800u,0x3f555800u,0x3f554000u,0x3f553000u,0x3f552000u,0x3f551000u,0x3f54f800u,0x3f54e800u,0x3f54d800u,0x3f54c000u,0x3f54b000u,0x3f54a000u,0x3f548800u,0x3f547800u,0x3f546800u,0x3f545800u,0x3f544000u,0x3f543000u,0x3f542000u,0x3f541000u,0x3f53f800u,0x3f53e800u,0x3f53d800u,0x3f53c000u,0x3f53b000u,0x3f53a000u,0x3f539000u,0x3f537800u,0x3f536800u,0x3f535800u,0x3f534800u,0x3f533000u,0x3f532000u,0x3f531000u,0x3f530000u,0x3f52e800u,0x3f52d800u,0x3f52c800u,0x3f52b800u,0x3f52a800u,0x3f529000u,0x3f528000u,0x3f527000u,0x3f526000u,0x3f524800u,0x3f523800u,0x3f522800u,0x3f521800u,0x3f520800u,0x3f51f000u,0x3f51e000u,0x3f51d000u,0x3f51c000u,0x3f51b000u,0x3f519800u,0x3f518800u,0x3f517800u,0x3f516800u,0x3f515800u,0x3f514000u,0x3f513000u,0x3f512000u,0x3f511000u,0x3f510000u,0x3f50e800u,0x3f50d800u,0x3f50c800u,0x3f50b800u,0x3f50a800u,0x3f509800u,0x3f508000u,0x3f507000u,0x3f506000u,0x3f505000u,0x3f504000u,0x3f503000u,0x3f502000u,0x3f500800u,0x3f4ff800u,0x3f4fe800u,0x3f4fd800u,0x3f4fc800u,0x3f4fb800u,0x3f4fa800u,0x3f4f9000u,0x3f4f8000u,0x3f4f7000u,0x3f4f6000u,0x3f4f5000u,0x3f4f4000u,0x3f4f3000u,0x3f4f2000u,0x3f4f0800u,0x3f4ef800u,0x3f4ee800u,0x3f4ed800u,0x3f4ec800u,0x3f4eb800u,0x3f4ea800u,0x3f4e9800u,0x3f4e8800u,0x3f4e7000u,0x3f4e6000u,0x3f4e5000u,0x3f4e4000u,0x3f4e3000u,0x3f4e2000u,0x3f4e1000u,0x3f4e0000u,0x3f4df000u,0x3f4de000u,0x3f4dd000u,0x3f4db800u,0x3f4da800u,0x3f4d9800u,0x3f4d8800u,0x3f4d7800u,0x3f4d6800u,0x3f4d5800u,0x3f4d4800u,0x3f4d3800u,0x3f4d2800u,0x3f4d1800u,0x3f4d0800u,0x3f4cf800u,0x3f4ce800u,0x3f4cd800u,0x3f4cc800u,0x3f4cb800u,0x3f4ca000u,0x3f4c9000u,0x3f4c8000u,0x3f4c7000u,0x3f4c6000u,0x3f4c5000u,0x3f4c4000u,0x3f4c3000u,0x3f4c2000u,0x3f4c1000u,0x3f4c0000u,0x3f4bf000u,0x3f4be000u,0x3f4bd000u,0x3f4bc000u,0x3f4bb000u,0x3f4ba000u,0x3f4b9000u,0x3f4b8000u,0x3f4b7000u,0x3f4b6000u,0x3f4b5000u,0x3f4b4000u,0x3f4b3000u,0x3f4b2000u,0x3f4b1000u,0x3f4b0000u,0x3f4af000u,0x3f4ae000u,0x3f4ad000u,0x3f4ac000u,0x3f4ab000u,0x3f4aa000u,0x3f4a9000u,0x3f4a8000u,0x3f4a7000u,0x3f4a6000u,0x3f4a5000u,0x3f4a4000u,0x3f4a3000u,0x3f4a2000u,0x3f4a1000u,0x3f4a0000u,0x3f49f000u,0x3f49e000u,0x3f49d000u,0x3f49c000u,0x3f49b800u,0x3f49a800u,0x3f499800u,0x3f498800u,0x3f497800u,0x3f496800u,0x3f495800u,0x3f494800u,0x3f493800u,0x3f492800u,0x3f491800u,0x3f490800u,0x3f48f800u,0x3f48e800u,0x3f48d800u,0x3f48c800u,0x3f48b800u,0x3f48b000u,0x3f48a000u,0x3f489000u,0x3f488000u,0x3f487000u,0x3f486000u,0x3f485000u,0x3f484000u,0x3f483000u,0x3f482000u,0x3f481000u,0x3f480000u,0x3f47f800u,0x3f47e800u,0x3f47d800u,0x3f47c800u,0x3f47b800u,0x3f47a800u,0x3f479800u,0x3f478800u,0x3f477800u,0x3f476800u,0x3f476000u,0x3f475000u,0x3f474000u,0x3f473000u,0x3f472000u,0x3f471000u,0x3f470000u,0x3f46f000u,0x3f46e000u,0x3f46d800u,0x3f46c800u,0x3f46b800u,0x3f46a800u,0x3f469800u,0x3f468800u,0x3f467800u,0x3f467000u,0x3f466000u,0x3f465000u,0x3f464000u,0x3f463000u,0x3f462000u,0x3f461000u,0x3f460800u,0x3f45f800u,0x3f45e800u,0x3f45d800u,0x3f45c800u,0x3f45b800u,0x3f45a800u,0x3f45a000u,0x3f459000u,0x3f458000u,0x3f457000u,0x3f456000u,0x3f455000u,0x3f454800u,0x3f453800u,0x3f452800u,0x3f451800u,0x3f450800u,0x3f44f800u,0x3f44f000u,0x3f44e000u,0x3f44d000u,0x3f44c000u,0x3f44b000u,0x3f44a800u,0x3f449800u,0x3f448800u,0x3f447800u,0x3f446800u,0x3f446000u,0x3f445000u,0x3f444000u,0x3f443000u,0x3f442000u,0x3f441800u,0x3f440800u,0x3f43f800u,0x3f43e800u,0x3f43d800u,0x3f43d000u,0x3f43c000u,0x3f43b000u,0x3f43a000u,0x3f439000u,0x3f438800u,0x3f437800u,0x3f436800u,0x3f435800u,0x3f435000u,0x3f434000u,0x3f433000u,0x3f432000u,0x3f431000u,0x3f430800u,0x3f42f800u,0x3f42e800u,0x3f42d800u,0x3f42d000u,0x3f42c000u,0x3f42b000u,0x3f42a000u,0x3f429800u,0x3f428800u,0x3f427800u,0x3f426800u,0x3f426000u,0x3f425000u,0x3f424000u,0x3f423000u,0x3f422800u,0x3f421800u,0x3f420800u,0x3f41f800u,0x3f41f000u,0x3f41e000u,0x3f41d000u,0x3f41c000u,0x3f41b800u,0x3f41a800u,0x3f419800u,0x3f418800u,0x3f418000u,0x3f417000u,0x3f416000u,0x3f415800u,0x3f414800u,0x3f413800u,0x3f412800u,0x3f412000u,0x3f411000u,0x3f410000u,0x3f40f800u,0x3f40e800u,0x3f40d800u,0x3f40c800u,0x3f40c000u,0x3f40b000u,0x3f40a000u,0x3f409800u,0x3f408800u,0x3f407800u,0x3f406800u,0x3f406000u,0x3f405000u,0x3f404000u,0x3f403800u,0x3f402800u,0x3f401800u,0x3f401000u,0x3f400000u,0x3f3ff000u,0x3f3fe800u,0x3f3fd800u,0x3f3fc800u,0x3f3fb800u,0x3f3fb000u,0x3f3fa000u,0x3f3f9000u,0x3f3f8800u,0x3f3f7800u,0x3f3f6800u,0x3f3f6000u,0x3f3f5000u,0x3f3f4000u,0x3f3f3800u,0x3f3f2800u,0x3f3f1800u,0x3f3f1000u,0x3f3f0000u,0x3f3ef000u,0x3f3ee800u,0x3f3ed800u,0x3f3ec800u,0x3f3ec000u,0x3f3eb000u,0x3f3ea000u,0x3f3e9800u,0x3f3e8800u,0x3f3e8000u,0x3f3e7000u,0x3f3e6000u,0x3f3e5800u,0x3f3e4800u,0x3f3e3800u,0x3f3e3000u,0x3f3e2000u,0x3f3e1000u,0x3f3e0800u,0x3f3df800u,0x3f3df000u,0x3f3de000u,0x3f3dd000u,0x3f3dc800u,0x3f3db800u,0x3f3da800u,0x3f3da000u,0x3f3d9000u,0x3f3d8000u,0x3f3d7800u,0x3f3d6800u,0x3f3d6000u,0x3f3d5000u,0x3f3d4000u,0x3f3d3800u,0x3f3d2800u,0x3f3d2000u,0x3f3d1000u,0x3f3d0000u,0x3f3cf800u,0x3f3ce800u,0x3f3cd800u,0x3f3cd000u,0x3f3cc000u,0x3f3cb800u,0x3f3ca800u,0x3f3c9800u,0x3f3c9000u,0x3f3c8000u,0x3f3c7800u,0x3f3c6800u,0x3f3c5800u,0x3f3c5000u,0x3f3c4000u,0x3f3c3800u,0x3f3c2800u,0x3f3c2000u,0x3f3c1000u,0x3f3c0000u,0x3f3bf800u,0x3f3be800u,0x3f3be000u,0x3f3bd000u,0x3f3bc000u,0x3f3bb800u,0x3f3ba800u,0x3f3ba000u,0x3f3b9000u,0x3f3b8800u,0x3f3b7800u,0x3f3b6800u,0x3f3b6000u,0x3f3b5000u,0x3f3b4800u,0x3f3b3800u,0x3f3b3000u,0x3f3b2000u,0x3f3b1000u,0x3f3b0800u,0x3f3af800u,0x3f3af000u,0x3f3ae000u,0x3f3ad800u,0x3f3ac800u,0x3f3ac000u,0x3f3ab000u,0x3f3aa000u,0x3f3a9800u,0x3f3a8800u,0x3f3a8000u,0x3f3a7000u,0x3f3a6800u,0x3f3a5800u,0x3f3a5000u,0x3f3a4000u,0x3f3a3800u,0x3f3a2800u,0x3f3a2000u,0x3f3a1000u,0x3f3a0000u,0x3f39f800u,0x3f39e800u,0x3f39e000u,0x3f39d000u,0x3f39c800u,0x3f39b800u,0x3f39b000u,0x3f39a000u,0x3f399800u,0x3f398800u,0x3f398000u,0x3f397000u,0x3f396800u,0x3f395800u,0x3f395000u,0x3f394000u,0x3f393800u,0x3f392800u,0x3f391800u,0x3f391000u,0x3f390000u,0x3f38f800u,0x3f38e800u,0x3f38e000u,0x3f38d000u,0x3f38c800u,0x3f38b800u,0x3f38b000u,0x3f38a000u,0x3f389800u,0x3f388800u,0x3f388000u,0x3f387000u,0x3f386800u,0x3f385800u,0x3f385000u,0x3f384000u,0x3f383800u,0x3f382800u,0x3f382000u,0x3f381800u,0x3f380800u,0x3f380000u,0x3f37f000u,0x3f37e800u,0x3f37d800u,0x3f37d000u,0x3f37c000u,0x3f37b800u,0x3f37a800u,0x3f37a000u,0x3f379000u,0x3f378800u,0x3f377800u,0x3f377000u,0x3f376000u,0x3f375800u,0x3f374800u,0x3f374000u,0x3f373000u,0x3f372800u,0x3f372000u,0x3f371000u,0x3f370800u,0x3f36f800u,0x3f36f000u,0x3f36e000u,0x3f36d800u,0x3f36c800u,0x3f36c000u,0x3f36b000u,0x3f36a800u,0x3f369800u,0x3f369000u,0x3f368800u,0x3f367800u,0x3f367000u,0x3f366000u,0x3f365800u,0x3f364800u,0x3f364000u,0x3f363000u,0x3f362800u,0x3f362000u,0x3f361000u,0x3f360800u,0x3f35f800u,0x3f35f000u,0x3f35e000u,0x3f35d800u,0x3f35d000u,0x3f35c000u,0x3f35b800u,0x3f35a800u,0x3f35a000u,0x3f359000u,0x3f358800u,0x3f358000u,0x3f357000u,0x3f356800u,0x3f355800u,0x3f355000u,0x3f354000u,0x3f353800u,0x3f353000u,0x3f352000u,0x3f351800u,0x3f350800u};\n"
    "static const uint32_t XRCP_T[2048] = {0x3f7ff000u,0x3f7fd000u,0x3f7fb000u,0x3f7f9000u,0x3f7f7000u,0x3f7f5000u,0x3f7f3000u,0x3f7f1000u,0x3f7ef000u,0x3f7ed000u,0x3f7eb000u,0x3f7e9000u,0x3f7e7000u,0x3f7e5000u,0x3f7e3000u,0x3f7e1000u,0x3f7df800u,0x3f7dd800u,0x3f7db800u,0x3f7d9800u,0x3f7d7800u,0x3f7d5800u,0x3f7d3800u,0x3f7d1800u,0x3f7cf800u,0x3f7cd800u,0x3f7cb800u,0x3f7c9800u,0x3f7c8000u,0x3f7c6000u,0x3f7c4000u,0x3f7c2000u,0x3f7c0000u,0x3f7be000u,0x3f7bc000u,0x3f7ba000u,0x3f7b8800u,0x3f7b6800u,0x3f7b4800u,0x3f7b2800u,0x3f7b0800u,0x3f7ae800u,0x3f7ac800u,0x3f7ab000u,0x3f7a9000u,0x3f7a7000u,0x3f7a5000u,0x3f7a3000u,0x3f7a1000u,0x3f79f800u,0x3f79d800u,0x3f79b800u,0x3f799800u,0x3f797800u,0x3f796000u,0x3f794000u,0x3f792000u,0x3f790000u,0x3f78e000u,0x3f78c800u,0x3f78a800u,0x3f788800u,0x3f786800u,0x3f785000u,0x3f783000u,0x3f781000u,0x3f77f000u,0x3f77d800u,0x3f77b800u,0x3f779800u,0x3f777800u,0x3f776000u,0x3f774000u,0x3f772000u,0x3f770000u,0x3f76e800u,0x3f76c800u,0x3f76a800u,0x3f769000u,0x3f767000u,0x3f765000u,0x3f763000u,0x3f761800u,0x3f75f800u,0x3f75d800u,0x3f75c000u,0x3f75a000u,0x3f758000u,0x3f756800u,0x3f754800u,0x3f752800u,0x3f751000u,0x3f74f000u,0x3f74d000u,0x3f74b800u,0x3f749800u,0x3f747800u,0x3f746000u,0x3f744000u,0x3f742000u,0x3f740800u,0x3f73e800u,0x3f73d000u,0x3f73b000u,0x3f739000u,0x3f737800u,0x3f735800u,0x3f733800u,0x3f732000u,0x3f730000u,0x3f72e800u,0x3f72c800u,0x3f72a800u,0x3f729000u,0x3f727000u,0x3f725800u,0x3f723800u,0x3f722000u,0x3f720000u,0x3f71e000u,0x3f71c800u,0x3f71a800u,0x3f719000u,0x3f717000u,0x3f715800u,0x3f713800u,0x3f711800u,0x3f710000u,0x3f70e000u,0x3f70c800u,0x3f70a800u,0x3f709000u,0x3f707000u,0x3f705800u,0x3f703800u,0x3f702000u,0x3f700000u,0x3f6fe800u,0x3f6fc800u,0x3f6fb000u,0x3f6f9000u,0x3f6f7800u,0x3f6f5800u,0x3f6f4000u,0x3f6f2000u,0x3f6f0800u,0x3f6ee800u,0x3f6ed000u,0x3f6eb000u,0x3f6e9800u,0x3f6e7800u,0x3f6e6000u,0x3f6e4000u,0x3f6e2800u,0x3f6e0800u,0x3f6df000u,0x3f6dd000u,0x3f6db800u,0x3f6da000u,0x3f6d8000u,0x3f6d6800u,0x3f6d4800u,0x3f6d3000u,0x3f6d1000u,0x3f6cf800u,0x3f6cd800u,0x3f6cc000u,0x3f6ca800u,0x3f6c8800u,0x3f6c7000u,0x3f6c5000u,0x3f6c3800u,0x3f6c2000u,0x3f6c0000u,0x3f6be800u,0x3f6bc800u,0x3f6bb000u,0x3f6b9800u,0x3f6b7800u,0x3f6b6000u,0x3f6b4000u,0x3f6b2800u,0x3f6b1000u,0x3f6af000u,0x3f6ad800u,0x3f6ac000u,0x3f6aa000u,0x3f6a8800u,0x3f6a7000u,0x3f6a5000u,0x3f6a3800u,0x3f6a2000u,0x3f6a0000u,0x3f69e800u,0x3f69c800u,0x3f69b000u,0x3f699800u,0x3f697800u,0x3f696000u,0x3f694800u,0x3f693000u,0x3f691000u,0x3f68f800u,0x3f68e000u,0x3f68c000u,0x3f68a800u,0x3f689000u,0x3f687000u,0x3f685800u,0x3f684000u,0x3f682000u,0x3f680800u,0x3f67f000u,0x3f67d800u,0x3f67b800u,0x3f67a000u,0x3f678800u,0x3f677000u,0x3f675000u,0x3f673800u,0x3f672000u,0x3f670000u,0x3f66e800u,0x3f66d000u,0x3f66b800u,0x3f669800u,0x3f668000u,0x3f666800u,0x3f665000u,0x3f663800u,0x3f661800u,0x3f660000u,0x3f65e800u,0x3f65d000u,0x3f65b000u,0x3f659800u,0x3f658000u,0x3f656800u,0x3f655000u,0x3f653000u,0x3f651800u,0x3f650000u,0x3f64e800u,0x3f64c800u,0x3f64b000u,0x3f649800u,0x3f648000u,0x3f646800u,0x3f645000u,0x3f643000u,0x3f641800u,0x3f640000u,0x3f63e800u,0x3f63d000u,0x3f63b800u,0x3f639800u,0x3f638000u,0x3f636800u,0x3f635000u,0x3f633800u,0x3f632000u,0x3f630000u,0x3f62e800u,0x3f62d000u,0x3f62b800u,0x3f62a000u,0x3f628800u,0x3f627000u,0x3f625000u,0x3f623800u,0x3f622000u,0x3f620800u,0x3f61f000u,0x3f61d800u,0x3f61c000u,0x3f61a800u,0x3f619000u,0x3f617000u,0x3f615800u,0x3f614000u,0x3f612800u,0x3f611000u,0x3f60f800u,0x3f60e000u,0x3f60c800u,0x3f60b000u,0x3f609800u,0x3f608000u,0x3f606000u,0x3f604800u,0x3f603000u,0x3f601800u,0x3f600000u,0x3f5fe800u,0x3f5fd000u,0x3f5fb800u,0x3f5fa000u,0x3f5f8800u,0x3f5f7000u,0x3f5f5800u,0x3f5f4000u,0x3f5f2800u,0x3f5f1000u,0x3f5ef800u,0x3f5ee000u,0x3f5ec800u,0x3f5eb000u,0x3f5e9800u,0x3f5e8000u,0x3f5e6800u,0x3f5e5000u,0x3f5e3000u,0x3f5e1800u,0x3f5e0000u,0x3f5de800u,0x3f5dd000u,0x3f5db800u,0x3f5da000u,0x3f5d8800u,0x3f5d7000u,0x3f5d5800u,0x3f5d4000u,0x3f5d3000u,0x3f5d1800u,0x3f5d0000u,0x3f5ce800u,0x3f5cd000u,0x3f5cb800u,0x3f5ca000u,0x3f5c8800u,0x3f5c7000u,0x3f5c5800u,0x3f5c4000u,0x3f5c2800u,0x3f5c1000u,0x3f5bf800u,0x3f5be000u,0x3f5bc800u,0x3f5bb000u,0x3f5b9800u,0x3f5b8000u,0x3f5b6800u,0x3f5b5000u,0x3f5b3800u,0x3f5b2000u,0x3f5b0800u,0x3f5af800u,0x3f5ae000u,0x3f5ac800u,0x3f5ab000u,0x3f5a9800u,0x3f5a8000u,0x3f5a6800u,0x3f5a5000u,0x3f5a3800u,0x3f5a2000u,0x3f5a0800u,0x3f59f800u,0x3f59e000u,0x3f59c800u,0x3f59b000u,0x3f599800u,0x3f598000u,0x3f596800u,0x3f595000u,0x3f593800u,0x3f592800u,0x3f591000u,0x3f58f800u,0x3f58e000u,0x3f58c800u,0x3f58b000u,0x3f589800u,0x3f588000u,0x3f587000u,0x3f585800u,0x3f584000u,0x3f582800u,0x3f581000u,0x3f57f800u,0x3f57e000u,0x3f57d000u,0x3f57b800u,0x3f57a000u,0x3f578800u,0x3f577000u,0x3f575800u,0x3f574800u,0x3f573000u,0x3f571800u,0x3f570000u,0x3f56e800u,0x3f56d000u,0x3f56c000u,0x3f56a800u,0x3f569000u,0x3f567800u,0x3f566000u,0x3f565000u,0x3f563800u,0x3f562000u,0x3f560800u,0x3f55f000u,0x3f55e000u,0x3f55c800u,0x3f55b000u,0x3f559800u,0x3f558800u,0x3f557000u,0x3f555800u,0x3f554000u,0x3f552800u,0x3f551800u,0x3f550000u,0x3f54e800u,0x3f54d000u,0x3f54c000u,0x3f54a800u,0x3f549000u,0x3f547800u,0x3f546800u,0x3f545000u,0x3f543800u,0x3f542000u,0x3f541000u,0x3f53f800u,0x3f53e000u,0x3f53c800u,0x3f53b800u,0x3f53a000u,0x3f538800u,0x3f537000u,0x3f536000u,0x3f534800u,0x3f533000u,0x3f531800u,0x3f530800u,0x3f52f000u,0x3f52d800u,0x3f52c800u,0x3f52b000u,0x3f529800u,0x3f528000u,0x3f527000u,0x3f525800u,0x3f524000u,0x3f523000u,0x3f521800u,0x3f520000u,0x3f51f000u,0x3f51d800u,0x3f51c000u,0x3f51b000u,0x3f519800u,0x3f518000u,0x3f517000u,0x3f515800u,0x3f514000u,0x3f512800u,0x3f511800u,0x3f510000u,0x3f50e800u,0x3f50d800u,0x3f50c000u,0x3f50a800u,0x3f509800u,0x3f508000u,0x3f507000u,0x3f505800u,0x3f504000u,0x3f503000u,0x3f501800u,0x3f500000u,0x3f4ff000u,0x3f4fd800u,0x3f4fc000u,0x3f4fb000u,0x3f4f9800u,0x3f4f8000u,0x3f4f7000u,0x3f4f5800u,0x3f4f4800u,0x3f4f3000u,0x3f4f1800u,0x3f4f0800u,0x3f4ef000u,0x3f4ee000u,0x3f4ec800u,0x3f4eb000u,0x3f4ea000u,0x3f4e8800u,0x3f4e7800u,0x3f4e6000u,0x3f4e4800u,0x3f4e3800u,0x3f4e2000u,0x3f4e1000u,0x3f4df800u,0x3f4de000u,0x3f4dd000u,0x3f4db800u,0x3f4da800u,0x3f4d9000u,0x3f4d7800u,0x3f4d6800u,0x3f4d5000u,0x3f4d4000u,0x3f4d2800u,0x3f4d1800u,0x3f4d0000u,0x3f4ce800u,0x3f4cd800u,0x3f4cc000u,0x3f4cb000u,0x3f4c9800u,0x3f4c8800u,0x3f4c7000u,0x3f4c6000u,0x3f4c4800u,0x3f4c3000u,0x3f4c2000u,0x3f4c0800u,0x3f4bf800u,0x3f4be000u,0x3f4bd000u,0x3f4bb800u,0x3f4ba800u,0x3f4b9000u,0x3f4b8000u,0x3f4b6800u,0x3f4b5800u,0x3f4b4000u,0x3f4b3000u,0x3f4b1800u,0x3f4b0800u,0x3f4af000u,0x3f4ad800u,0x3f4ac800u,0x3f4ab000u,0x3f4aa000u,0x3f4a8800u,0x3f4a7800u,0x3f4a6000u,0x3f4a5000u,0x3f4a3800u,0x3f4a2800u,0x3f4a1000u,0x3f4a0000u,0x3f49e800u,0x3f49d800u,0x3f49c800u,0x3f49b000u,0x3f49a000u,0x3f498800u,0x3f497800u,0x3f496000u,0x3f495000u,0x3f493800u,0x3f492800u,0x3f491000u,0x3f490000u,0x3f48e800u,0x3f48d800u,0x3f48c000u,0x3f48b000u,0x3f489800u,0x3f488800u,0x3f487800u,0x3f486000u,0x3f485000u,0x3f483800u,0x3f482800u,0x3f481000u,0x3f480000u,0x3f47e800u,0x3f47d800u,0x3f47c800u,0x3f47b000u,0x3f47a000u,0x3f478800u,0x3f477800u,0x3f476000u,0x3f475000u,0x3f474000u,0x3f472800u,0x3f471800u,0x3f470000u,0x3f46f000u,0x3f46d800u,0x3f46c800u,0x3f46b800u,0x3f46a000u,0x3f469000u,0x3f467800u,0x3f466800u,0x3f465800u,0x3f464000u,0x3f463000u,0x3f461800u,0x3f460800u,0x3f45f800u,0x3f45e000u,0x3f45d000u,0x3f45b800u,0x3f45a800u,0x3f459800u,0x3f458000u,0x3f457000u,0x3f456000u,0x3f454800u,0x3f453800u,0x3f452000u,0x3f451000u,0x3f450000u,0x3f44e800u,0x3f44d800u,0x3f44c800u,0x3f44b000u,0x3f44a000u,0x3f448800u,0x3f447800u,0x3f446800u,0x3f445000u,0x3f444000u,0x3f443000u,0x3f441800u,0x3f440800u,0x3f43f800u,0x3f43e000u,0x3f43d000u,0x3f43c000u,0x3f43a800u,0x3f439800u,0x3f438800u,0x3f437000u,0x3f436000u,0x3f435000u,0x3f433800u,0x3f432800u,0x3f431800u,0x3f430000u,0x3f42f000u,0x3f42e000u,0x3f42c800u,0x3f42b800u,0x3f42a800u,0x3f429000u,0x3f428000u,0x3f427000u,0x3f426000u,0x3f424800u,0x3f423800u,0x3f422800u,0x3f421000u,0x3f420000u,0x3f41f000u,0x3f41d800u,0x3f41c800u,0x3f41b800u,0x3f41a800u,0x3f419000u,0x3f418000u,0x3f417000u,0x3f415800u,0x3f414800u,0x3f413800u,0x3f412800u,0x3f411000u,0x3f410000u,0x3f40f000u,0x3f40d800u,0x3f40c800u,0x3f40b800u,0x3f40a800u,0x3f409000u,0x3f408000u,0x3f407000u,0x3f406000u,0x3f404800u,0x3f403800u,0x3f402800u,0x3f401800u,0x3f400000u,0x3f3ff000u,0x3f3fe000u,0x3f3fd000u,0x3f3fb800u,0x3f3fa800u,0x3f3f9800u,0x3f3f8800u,0x3f3f7000u,0x3f3f6000u,0x3f3f5000u,0x3f3f4000u,0x3f3f2800u,0x3f3f1800u,0x3f3f0800u,0x3f3ef800u,0x3f3ee800u,0x3f3ed000u,0x3f3ec000u,0x3f3eb000u,0x3f3ea000u,0x3f3e8800u,0x3f3e7800u,0x3f3e6800u,0x3f3e5800u,0x3f3e4800u,0x3f3e3000u,0x3f3e2000u,0x3f3e1000u,0x3f3e0000u,0x3f3df000u,0x3f3dd800u,0x3f3dc800u,0x3f3db800u,0x3f3da800u,0x3f3d9800u,0x3f3d8000u,0x3f3d7000u,0x3f3d6000u,0x3f3d5000u,0x3f3d4000u,0x3f3d2800u,0x3f3d1800u,0x3f3d0800u,0x3f3cf800u,0x3f3ce800u,0x3f3cd800u,0x3f3cc000u,0x3f3cb000u,0x3f3ca000u,0x3f3c9000u,0x3f3c8000u,0x3f3c7000u,0x3f3c5800u,0x3f3c4800u,0x3f3c3800u,0x3f3c2800u,0x3f3c1800u,0x3f3c0800u,0x3f3bf000u,0x3f3be000u,0x3f3bd000u,0x3f3bc000u,0x3f3bb000u,0x3f3ba000u,0x3f3b9000u,0x3f3b7800u,0x3f3b6800u,0x3f3b5800u,0x3f3b4800u,0x3f3b3800u,0x3f3b2800u,0x3f3b1800u,0x3f3b0000u,0x3f3af000u,0x3f3ae000u,0x3f3ad000u,0x3f3ac000u,0x3f3ab000u,0x3f3aa000u,0x3f3a8800u,0x3f3a7800u,0x3f3a6800u,0x3f3a5800u,0x3f3a4800u,0x3f3a3800u,0x3f3a2800u,0x3f3a1800u,0x3f3a0800u,0x3f39f000u,0x3f39e000u,0x3f39d000u,0x3f39c000u,0x3f39b000u,0x3f39a000u,0x3f399000u,0x3f398000u,0x3f397000u,0x3f395800u,0x3f394800u,0x3f393800u,0x3f392800u,0x3f391800u,0x3f390800u,0x3f38f800u,0x3f38e800u,0x3f38d800u,0x3f38c800u,0x3f38b800u,0x3f38a800u,0x3f389000u,0x3f388000u,0x3f387000u,0x3f386000u,0x3f385000u,0x3f384000u,0x3f383000u,0x3f382000u,0x3f381000u,0x3f380000u,0x3f37f000u,0x3f37e000u,0x3f37d000u,0x3f37c000u,0x3f37a800u,0x3f379800u,0x3f378800u,0x3f377800u,0x3f376800u,0x3f375800u,0x3f374800u,0x3f373800u,0x3f372800u,0x3f371800u,0x3f370800u,0x3f36f800u,0x3f36e800u,0x3f36d800u,0x3f36c800u,0x3f36b800u,0x3f36a800u,0x3f369800u,0x3f368800u,0x3f367800u,0x3f366800u,0x3f365800u,0x3f364800u,0x3f363000u,0x3f362000u,0x3f361000u,0x3f360000u,0x3f35f000u,0x3f35e000u,0x3f35d000u,0x3f35c000u,0x3f35b000u,0x3f35a000u,0x3f359000u,0x3f358000u,0x3f357000u,0x3f356000u,0x3f355000u,0x3f354000u,0x3f353000u,0x3f352000u,0x3f351000u,0x3f350000u,0x3f34f000u,0x3f34e000u,0x3f34d000u,0x3f34c000u,0x3f34b000u,0x3f34a000u,0x3f349000u,0x3f348000u,0x3f347000u,0x3f346000u,0x3f345000u,0x3f344000u,0x3f343000u,0x3f342000u,0x3f341000u,0x3f340000u,0x3f33f000u,0x3f33e000u,0x3f33d000u,0x3f33c800u,0x3f33b800u,0x3f33a800u,0x3f339800u,0x3f338800u,0x3f337800u,0x3f336800u,0x3f335800u,0x3f334800u,0x3f333800u,0x3f332800u,0x3f331800u,0x3f330800u,0x3f32f800u,0x3f32e800u,0x3f32d800u,0x3f32c800u,0x3f32b800u,0x3f32a800u,0x3f329800u,0x3f328800u,0x3f327800u,0x3f326800u,0x3f326000u,0x3f325000u,0x3f324000u,0x3f323000u,0x3f322000u,0x3f321000u,0x3f320000u,0x3f31f000u,0x3f31e000u,0x3f31d000u,0x3f31c000u,0x3f31b000u,0x3f31a000u,0x3f319000u,0x3f318000u,0x3f317800u,0x3f316800u,0x3f315800u,0x3f314800u,0x3f313800u,0x3f312800u,0x3f311800u,0x3f310800u,0x3f30f800u,0x3f30e800u,0x3f30d800u,0x3f30c800u,0x3f30c000u,0x3f30b000u,0x3f30a000u,0x3f309000u,0x3f308000u,0x3f307000u,0x3f306000u,0x3f305000u,0x3f304000u,0x3f303000u,0x3f302800u,0x3f301800u,0x3f300800u,0x3f2ff800u,0x3f2fe800u,0x3f2fd800u,0x3f2fc800u,0x3f2fb800u,0x3f2fa800u,0x3f2fa000u,0x3f2f9000u,0x3f2f8000u,0x3f2f7000u,0x3f2f6000u,0x3f2f5000u,0x3f2f4000u,0x3f2f3000u,0x3f2f2800u,0x3f2f1800u,0x3f2f0800u,0x3f2ef800u,0x3f2ee800u,0x3f2ed800u,0x3f2ec800u,0x3f2eb800u,0x3f2eb000u,0x3f2ea000u,0x3f2e9000u,0x3f2e8000u,0x3f2e7000u,0x3f2e6000u,0x3f2e5000u,0x3f2e4800u,0x3f2e3800u,0x3f2e2800u,0x3f2e1800u,0x3f2e0800u,0x3f2df800u,0x3f2df000u,0x3f2de000u,0x3f2dd000u,0x3f2dc000u,0x3f2db000u,0x3f2da000u,0x3f2d9000u,0x3f2d8800u,0x3f2d7800u,0x3f2d6800u,0x3f2d5800u,0x3f2d4800u,0x3f2d3800u,0x3f2d3000u,0x3f2d2000u,0x3f2d1000u,0x3f2d0000u,0x3f2cf000u,0x3f2ce000u,0x3f2cd800u,0x3f2cc800u,0x3f2cb800u,0x3f2ca800u,0x3f2c9800u,0x3f2c9000u,0x3f2c8000u,0x3f2c7000u,0x3f2c6000u,0x3f2c5000u,0x3f2c4000u,0x3f2c3800u,0x3f2c2800u,0x3f2c1800u,0x3f2c0800u,0x3f2bf800u,0x3f2bf000u,0x3f2be000u,0x3f2bd000u,0x3f2bc000u,0x3f2bb000u,0x3f2ba800u,0x3f2b9800u,0x3f2b8800u,0x3f2b7800u,0x3f2b6800u,0x3f2b6000u,0x3f2b5000u,0x3f2b4000u,0x3f2b3000u,0x3f2b2000u,0x3f2b1800u,0x3f2b0800u,0x3f2af800u,0x3f2ae800u,0x3f2ae000u,0x3f2ad000u,0x3f2ac000u,0x3f2ab000u,0x3f2aa000u,0x3f2a9800u,0x3f2a8800u,0x3f2a7800u,0x3f2a6800u,0x3f2a6000u,0x3f2a5000u,0x3f2a4000u,0x3f2a3000u,0x3f2a2000u,0x3f2a1800u,0x3f2a0800u,0x3f29f800u,0x3f29e800u,0x3f29e000u,0x3f29d000u,0x3f29c000u,0x3f29b000u,0x3f29a800u,0x3f299800u,0x3f298800u,0x3f297800u,0x3f297000u,0x3f296000u,0x3f295000u,0x3f294000u,0x3f293800u,0x3f292800u,0x3f291800u,0x3f290800u,0x3f290000u,0x3f28f000u,0x3f28e000u,0x3f28d000u,0x3f28c800u,0x3f28b800u,0x3f28a800u,0x3f289800u,0x3f289000u,0x3f288000u,0x3f287000u,0x3f286800u,0x3f285800u,0x3f284800u,0x3f283800u,0x3f283000u,0x3f282000u,0x3f281000u,0x3f280000u,0x3f27f800u,0x3f27e800u,0x3f27d800u,0x3f27d000u,0x3f27c000u,0x3f27b000u,0x3f27a000u,0x3f279800u,0x3f278800u,0x3f277800u,0x3f277000u,0x3f276000u,0x3f275000u,0x3f274000u,0x3f273800u,0x3f272800u,0x3f271800u,0x3f271000u,0x3f270000u,0x3f26f000u,0x3f26e800u,0x3f26d800u,0x3f26c800u,0x3f26b800u,0x3f26b000u,0x3f26a000u,0x3f269000u,0x3f268800u,0x3f267800u,0x3f266800u,0x3f266000u,0x3f265000u,0x3f264000u,0x3f263800u,0x3f262800u,0x3f261800u,0x3f260800u,0x3f260000u,0x3f25f000u,0x3f25e000u,0x3f25d800u,0x3f25c800u,0x3f25b800u,0x3f25b000u,0x3f25a000u,0x3f259000u,0x3f258800u,0x3f257800u,0x3f256800u,0x3f256000u,0x3f255000u,0x3f254000u,0x3f253800u,0x3f252800u,0x3f251800u,0x3f251000u,0x3f250000u,0x3f24f000u,0x3f24e800u,0x3f24d800u,0x3f24c800u,0x3f24c000u,0x3f24b000u,0x3f24a000u,0x3f249800u,0x3f248800u,0x3f247800u,0x3f247000u,0x3f246000u,0x3f245000u,0x3f244800u,0x3f243800u,0x3f243000u,0x3f242000u,0x3f241000u,0x3f240800u,0x3f23f800u,0x3f23e800u,0x3f23e000u,0x3f23d000u,0x3f23c000u,0x3f23b800u,0x3f23a800u,0x3f23a000u,0x3f239000u,0x3f238000u,0x3f237800u,0x3f236800u,0x3f235800u,0x3f235000u,0x3f234000u,0x3f233000u,0x3f232800u,0x3f231800u,0x3f231000u,0x3f230000u,0x3f22f000u,0x3f22e800u,0x3f22d800u,0x3f22d000u,0x3f22c000u,0x3f22b000u,0x3f22a800u,0x3f229800u,0x3f228800u,0x3f228000u,0x3f227000u,0x3f226800u,0x3f225800u,0x3f224800u,0x3f224000u,0x3f223000u,0x3f222800u,0x3f221800u,0x3f220800u,0x3f220000u,0x3f21f000u,0x3f21e800u,0x3f21d800u,0x3f21c800u,0x3f21c000u,0x3f21b000u,0x3f21a800u,0x3f219800u,0x3f218800u,0x3f218000u,0x3f217000u,0x3f216800u,0x3f215800u,0x3f214800u,0x3f214000u,0x3f213000u,0x3f212800u,0x3f211800u,0x3f210800u,0x3f210000u,0x3f20f000u,0x3f20e800u,0x3f20d800u,0x3f20d000u,0x3f20c000u,0x3f20b000u,0x3f20a800u,0x3f209800u,0x3f209000u,0x3f208000u,0x3f207800u,0x3f206800u,0x3f205800u,0x3f205000u,0x3f204000u,0x3f203800u,0x3f202800u,0x3f202000u,0x3f201000u,0x3f200000u,0x3f1ff800u,0x3f1fe800u,0x3f1fe000u,0x3f1fd000u,0x3f1fc800u,0x3f1fb800u,0x3f1fb000u,0x3f1fa000u,0x3f1f9000u,0x3f1f8800u,0x3f1f7800u,0x3f1f7000u,0x3f1f6000u,0x3f1f5800u,0x3f1f4800u,0x3f1f4000u,0x3f1f3000u,0x3f1f2000u,0x3f1f1800u,0x3f1f0800u,0x3f1f0000u,0x3f1ef000u,0x3f1ee800u,0x3f1ed800u,0x3f1ed000u,0x3f1ec000u,0x3f1eb800u,0x3f1ea800u,0x3f1ea000u,0x3f1e9000u,0x3f1e8000u,0x3f1e7800u,0x3f1e6800u,0x3f1e6000u,0x3f1e5000u,0x3f1e4800u,0x3f1e3800u,0x3f1e3000u,0x3f1e2000u,0x3f1e1800u,0x3f1e0800u,0x3f1e0000u,0x3f1df000u,0x3f1de800u,0x3f1dd800u,0x3f1dd000u,0x3f1dc000u,0x3f1db800u,0x3f1da800u,0x3f1da000u,0x3f1d9000u,0x3f1d8000u,0x3f1d7800u,0x3f1d6800u,0x3f1d6000u,0x3f1d5000u,0x3f1d4800u,0x3f1d3800u,0x3f1d3000u,0x3f1d2000u,0x3f1d1800u,0x3f1d0800u,0x3f1d0000u,0x3f1cf000u,0x3f1ce800u,0x3f1cd800u,0x3f1cd000u,0x3f1cc000u,0x3f1cb800u,0x3f1ca800u,0x3f1ca000u,0x3f1c9000u,0x3f1c8800u,0x3f1c7800u,0x3f1c7000u,0x3f1c6000u,0x3f1c5800u,0x3f1c4800u,0x3f1c4000u,0x3f1c3000u,0x3f1c2800u,0x3f1c1800u,0x3f1c1000u,0x3f1c0000u,0x3f1bf800u,0x3f1bf000u,0x3f1be000u,0x3f1bd800u,0x3f1bc800u,0x3f1bc000u,0x3f1bb000u,0x3f1ba800u,0x3f1b9800u,0x3f1b9000u,0x3f1b8000u,0x3f1b7800u,0x3f1b6800u,0x3f1b6000u,0x3f1b5000u,0x3f1b4800u,0x3f1b3800u,0x3f1b3000u,0x3f1b2000u,0x3f1b1800u,0x3f1b0800u,0x3f1b0000u,0x3f1af800u,0x3f1ae800u,0x3f1ae000u,0x3f1ad000u,0x3f1ac800u,0x3f1ab800u,0x3f1ab000u,0x3f1aa000u,0x3f1a9800u,0x3f1a8800u,0x3f1a8000u,0x3f1a7000u,0x3f1a6800u,0x3f1a6000u,0x3f1a5000u,0x3f1a4800u,0x3f1a3800u,0x3f1a3000u,0x3f1a2000u,0x3f1a1800u,0x3f1a0800u,0x3f1a0000u,0x3f19f800u,0x3f19e800u,0x3f19e000u,0x3f19d000u,0x3f19c800u,0x3f19b800u,0x3f19b000u,0x3f19a000u,0x3f199800u,0x3f199000u,0x3f198000u,0x3f197800u,0x3f196800u,0x3f196000u,0x3f195000u,0x3f194800u,0x3f193800u,0x3f193000u,0x3f192800u,0x3f191800u,0x3f191000u,0x3f190000u,0x3f18f800u,0x3f18e800u,0x3f18e000u,0x3f18d800u,0x3f18c800u,0x3f18c000u,0x3f18b000u,0x3f18a800u,0x3f189800u,0x3f189000u,0x3f188800u,0x3f187800u,0x3f187000u,0x3f186000u,0x3f185800u,0x3f185000u,0x3f184000u,0x3f183800u,0x3f182800u,0x3f182000u,0x3f181000u,0x3f180800u,0x3f180000u,0x3f17f000u,0x3f17e800u,0x3f17d800u,0x3f17d000u,0x3f17c800u,0x3f17b800u,0x3f17b000u,0x3f17a000u,0x3f179800u,0x3f179000u,0x3f178000u,0x3f177800u,0x3f176800u,0x3f176000u,0x3f175800u,0x3f174800u,0x3f174000u,0x3f173000u,0x3f172800u,0x3f172000u,0x3f171000u,0x3f170800u,0x3f16f800u,0x3f16f000u,0x3f16e800u,0x3f16d800u,0x3f16d000u,0x3f16c800u,0x3f16b800u,0x3f16b000u,0x3f16a000u,0x3f169800u,0x3f169000u,0x3f168000u,0x3f167800u,0x3f166800u,0x3f166000u,0x3f165800u,0x3f164800u,0x3f164000u,0x3f163800u,0x3f162800u,0x3f162000u,0x3f161000u,0x3f160800u,0x3f160000u,0x3f15f000u,0x3f15e800u,0x3f15e000u,0x3f15d000u,0x3f15c800u,0x3f15b800u,0x3f15b000u,0x3f15a800u,0x3f159800u,0x3f159000u,0x3f158800u,0x3f157800u,0x3f157000u,0x3f156800u,0x3f155800u,0x3f155000u,0x3f154000u,0x3f153800u,0x3f153000u,0x3f152000u,0x3f151800u,0x3f151000u,0x3f150000u,0x3f14f800u,0x3f14f000u,0x3f14e000u,0x3f14d800u,0x3f14d000u,0x3f14c000u,0x3f14b800u,0x3f14a800u,0x3f14a000u,0x3f149800u,0x3f148800u,0x3f148000u,0x3f147800u,0x3f146800u,0x3f146000u,0x3f145800u,0x3f144800u,0x3f144000u,0x3f143800u,0x3f142800u,0x3f142000u,0x3f141800u,0x3f140800u,0x3f140000u,0x3f13f800u,0x3f13e800u,0x3f13e000u,0x3f13d800u,0x3f13c800u,0x3f13c000u,0x3f13b800u,0x3f13a800u,0x3f13a000u,0x3f139800u,0x3f138800u,0x3f138000u,0x3f137800u,0x3f136800u,0x3f136000u,0x3f135800u,0x3f134800u,0x3f134000u,0x3f133800u,0x3f132800u,0x3f132000u,0x3f131800u,0x3f130800u,0x3f130000u,0x3f12f800u,0x3f12e800u,0x3f12e000u,0x3f12d800u,0x3f12d000u,0x3f12c000u,0x3f12b800u,0x3f12b000u,0x3f12a000u,0x3f129800u,0x3f129000u,0x3f128000u,0x3f127800u,0x3f127000u,0x3f126000u,0x3f125800u,0x3f125000u,0x3f124000u,0x3f123800u,0x3f123000u,0x3f122800u,0x3f121800u,0x3f121000u,0x3f120800u,0x3f11f800u,0x3f11f000u,0x3f11e800u,0x3f11d800u,0x3f11d000u,0x3f11c800u,0x3f11c000u,0x3f11b000u,0x3f11a800u,0x3f11a000u,0x3f119000u,0x3f118800u,0x3f118000u,0x3f117800u,0x3f116800u,0x3f116000u,0x3f115800u,0x3f114800u,0x3f114000u,0x3f113800u,0x3f112800u,0x3f112000u,0x3f111800u,0x3f111000u,0x3f110000u,0x3f10f800u,0x3f10f000u,0x3f10e800u,0x3f10d800u,0x3f10d000u,0x3f10c800u,0x3f10b800u,0x3f10b000u,0x3f10a800u,0x3f10a000u,0x3f109000u,0x3f108800u,0x3f108000u,0x3f107000u,0x3f106800u,0x3f106000u,0x3f105800u,0x3f104800u,0x3f104000u,0x3f103800u,0x3f103000u,0x3f102000u,0x3f101800u,0x3f101000u,0x3f100000u,0x3f0ff800u,0x3f0ff000u,0x3f0fe800u,0x3f0fd800u,0x3f0fd000u,0x3f0fc800u,0x3f0fc000u,0x3f0fb000u,0x3f0fa800u,0x3f0fa000u,0x3f0f9800u,0x3f0f8800u,0x3f0f8000u,0x3f0f7800u,0x3f0f7000u,0x3f0f6000u,0x3f0f5800u,0x3f0f5000u,0x3f0f4800u,0x3f0f3800u,0x3f0f3000u,0x3f0f2800u,0x3f0f2000u,0x3f0f1000u,0x3f0f0800u,0x3f0f0000u,0x3f0ef800u,0x3f0ee800u,0x3f0ee000u,0x3f0ed800u,0x3f0ed000u,0x3f0ec000u,0x3f0eb800u,0x3f0eb000u,0x3f0ea800u,0x3f0e9800u,0x3f0e9000u,0x3f0e8800u,0x3f0e8000u,0x3f0e7000u,0x3f0e6800u,0x3f0e6000u,0x3f0e5800u,0x3f0e4800u,0x3f0e4000u,0x3f0e3800u,0x3f0e3000u,0x3f0e2800u,0x3f0e1800u,0x3f0e1000u,0x3f0e0800u,0x3f0e0000u,0x3f0df000u,0x3f0de800u,0x3f0de000u,0x3f0dd800u,0x3f0dc800u,0x3f0dc000u,0x3f0db800u,0x3f0db000u,0x3f0da800u,0x3f0d9800u,0x3f0d9000u,0x3f0d8800u,0x3f0d8000u,0x3f0d7000u,0x3f0d6800u,0x3f0d6000u,0x3f0d5800u,0x3f0d5000u,0x3f0d4000u,0x3f0d3800u,0x3f0d3000u,0x3f0d2800u,0x3f0d1800u,0x3f0d1000u,0x3f0d0800u,0x3f0d0000u,0x3f0cf800u,0x3f0ce800u,0x3f0ce000u,0x3f0cd800u,0x3f0cd000u,0x3f0cc800u,0x3f0cb800u,0x3f0cb000u,0x3f0ca800u,0x3f0ca000u,0x3f0c9800u,0x3f0c8800u,0x3f0c8000u,0x3f0c7800u,0x3f0c7000u,0x3f0c6000u,0x3f0c5800u,0x3f0c5000u,0x3f0c4800u,0x3f0c4000u,0x3f0c3000u,0x3f0c2800u,0x3f0c2000u,0x3f0c1800u,0x3f0c1000u,0x3f0c0000u,0x3f0bf800u,0x3f0bf000u,0x3f0be800u,0x3f0be000u,0x3f0bd800u,0x3f0bc800u,0x3f0bc000u,0x3f0bb800u,0x3f0bb000u,0x3f0ba800u,0x3f0b9800u,0x3f0b9000u,0x3f0b8800u,0x3f0b8000u,0x3f0b7800u,0x3f0b6800u,0x3f0b6000u,0x3f0b5800u,0x3f0b5000u,0x3f0b4800u,0x3f0b4000u,0x3f0b3000u,0x3f0b2800u,0x3f0b2000u,0x3f0b1800u,0x3f0b1000u,0x3f0b0000u,0x3f0af800u,0x3f0af000u,0x3f0ae800u,0x3f0ae000u,0x3f0ad800u,0x3f0ac800u,0x3f0ac000u,0x3f0ab800u,0x3f0ab000u,0x3f0aa800u,0x3f0a9800u,0x3f0a9000u,0x3f0a8800u,0x3f0a8000u,0x3f0a7800u,0x3f0a7000u,0x3f0a6000u,0x3f0a5800u,0x3f0a5000u,0x3f0a4800u,0x3f0a4000u,0x3f0a3800u,0x3f0a2800u,0x3f0a2000u,0x3f0a1800u,0x3f0a1000u,0x3f0a0800u,0x3f0a0000u,0x3f09f000u,0x3f09e800u,0x3f09e000u,0x3f09d800u,0x3f09d000u,0x3f09c800u,0x3f09c000u,0x3f09b000u,0x3f09a800u,0x3f09a000u,0x3f099800u,0x3f099000u,0x3f098800u,0x3f097800u,0x3f097000u,0x3f096800u,0x3f096000u,0x3f095800u,0x3f095000u,0x3f094800u,0x3f093800u,0x3f093000u,0x3f092800u,0x3f092000u,0x3f091800u,0x3f091000u,0x3f090000u,0x3f08f800u,0x3f08f000u,0x3f08e800u,0x3f08e000u,0x3f08d800u,0x3f08d000u,0x3f08c000u,0x3f08b800u,0x3f08b000u,0x3f08a800u,0x3f08a000u,0x3f089800u,0x3f089000u,0x3f088000u,0x3f087800u,0x3f087000u,0x3f086800u,0x3f086000u,0x3f085800u,0x3f085000u,0x3f084800u,0x3f083800u,0x3f083000u,0x3f082800u,0x3f082000u,0x3f081800u,0x3f081000u,0x3f080800u,0x3f080000u,0x3f07f000u,0x3f07e800u,0x3f07e000u,0x3f07d800u,0x3f07d000u,0x3f07c800u,0x3f07c000u,0x3f07b000u,0x3f07a800u,0x3f07a000u,0x3f079800u,0x3f079000u,0x3f078800u,0x3f078000u,0x3f077800u,0x3f077000u,0x3f076000u,0x3f075800u,0x3f075000u,0x3f074800u,0x3f074000u,0x3f073800u,0x3f073000u,0x3f072800u,0x3f071800u,0x3f071000u,0x3f070800u,0x3f070000u,0x3f06f800u,0x3f06f000u,0x3f06e800u,0x3f06e000u,0x3f06d800u,0x3f06c800u,0x3f06c000u,0x3f06b800u,0x3f06b000u,0x3f06a800u,0x3f06a000u,0x3f069800u,0x3f069000u,0x3f068800u,0x3f068000u,0x3f067000u,0x3f066800u,0x3f066000u,0x3f065800u,0x3f065000u,0x3f064800u,0x3f064000u,0x3f063800u,0x3f063000u,0x3f062000u,0x3f061800u,0x3f061000u,0x3f060800u,0x3f060000u,0x3f05f800u,0x3f05f000u,0x3f05e800u,0x3f05e000u,0x3f05d800u,0x3f05d000u,0x3f05c000u,0x3f05b800u,0x3f05b000u,0x3f05a800u,0x3f05a000u,0x3f059800u,0x3f059000u,0x3f058800u,0x3f058000u,0x3f057800u,0x3f057000u,0x3f056000u,0x3f055800u,0x3f055000u,0x3f054800u,0x3f054000u,0x3f053800u,0x3f053000u,0x3f052800u,0x3f052000u,0x3f051800u,0x3f051000u,0x3f050800u,0x3f04f800u,0x3f04f000u,0x3f04e800u,0x3f04e000u,0x3f04d800u,0x3f04d000u,0x3f04c800u,0x3f04c000u,0x3f04b800u,0x3f04b000u,0x3f04a800u,0x3f04a000u,0x3f049800u,0x3f048800u,0x3f048000u,0x3f047800u,0x3f047000u,0x3f046800u,0x3f046000u,0x3f045800u,0x3f045000u,0x3f044800u,0x3f044000u,0x3f043800u,0x3f043000u,0x3f042800u,0x3f042000u,0x3f041800u,0x3f040800u,0x3f040000u,0x3f03f800u,0x3f03f000u,0x3f03e800u,0x3f03e000u,0x3f03d800u,0x3f03d000u,0x3f03c800u,0x3f03c000u,0x3f03b800u,0x3f03b000u,0x3f03a800u,0x3f03a000u,0x3f039800u,0x3f039000u,0x3f038800u,0x3f037800u,0x3f037000u,0x3f036800u,0x3f036000u,0x3f035800u,0x3f035000u,0x3f034800u,0x3f034000u,0x3f033800u,0x3f033000u,0x3f032800u,0x3f032000u,0x3f031800u,0x3f031000u,0x3f030800u,0x3f030000u,0x3f02f800u,0x3f02f000u,0x3f02e800u,0x3f02d800u,0x3f02d000u,0x3f02c800u,0x3f02c000u,0x3f02b800u,0x3f02b000u,0x3f02a800u,0x3f02a000u,0x3f029800u,0x3f029000u,0x3f028800u,0x3f028000u,0x3f027800u,0x3f027000u,0x3f026800u,0x3f026000u,0x3f025800u,0x3f025000u,0x3f024800u,0x3f024000u,0x3f023800u,0x3f023000u,0x3f022800u,0x3f022000u,0x3f021800u,0x3f021000u,0x3f020000u,0x3f01f800u,0x3f01f000u,0x3f01e800u,0x3f01e000u,0x3f01d800u,0x3f01d000u,0x3f01c800u,0x3f01c000u,0x3f01b800u,0x3f01b000u,0x3f01a800u,0x3f01a000u,0x3f019800u,0x3f019000u,0x3f018800u,0x3f018000u,0x3f017800u,0x3f017000u,0x3f016800u,0x3f016000u,0x3f015800u,0x3f015000u,0x3f014800u,0x3f014000u,0x3f013800u,0x3f013000u,0x3f012800u,0x3f012000u,0x3f011800u,0x3f011000u,0x3f010800u,0x3f010000u,0x3f00f800u,0x3f00f000u,0x3f00e800u,0x3f00e000u,0x3f00d800u,0x3f00d000u,0x3f00c800u,0x3f00c000u,0x3f00b800u,0x3f00b000u,0x3f00a800u,0x3f00a000u,0x3f009800u,0x3f009000u,0x3f008800u,0x3f008000u,0x3f007800u,0x3f007000u,0x3f006800u,0x3f006000u,0x3f005800u,0x3f005000u,0x3f004800u,0x3f004000u,0x3f003800u,0x3f003000u,0x3f002800u,0x3f002000u,0x3f001800u,0x3f001000u,0x3f000800u};\n"
    "static inline uint32_t XRSQRT(uint32_t v) { uint32_t s = v >> 31, e = (v >> 23) & 0xff, m = v & 0x7fffff;\n"
    "    if (e == 0xff) return m ? v | 0x400000u : (s ? 0xffc00000u : 0); if (e == 0) return (s << 31) | 0x7f800000u; if (s) return 0xffc00000u;\n"
    "    uint32_t b = XRSQRT_T[((e & 1) << 10) | (m >> 13)]; int be = (e & 1) ? 127 : 128; int re = (int)((b >> 23) & 0xff) - ((int)e - be) / 2;\n"
    "    return (b & 0x807fffffu) | ((uint32_t)re << 23); }\n"
    "static inline uint32_t XRCP(uint32_t v) { uint32_t s = v >> 31, e = (v >> 23) & 0xff, m = v & 0x7fffff;\n"
    "    if (e == 0xff) return m ? v | 0x400000u : (s << 31); if (e == 0) return (s << 31) | 0x7f800000u;\n"
    "    uint32_t b = XRCP_T[m >> 12]; int re = (int)((b >> 23) & 0xff) - ((int)e - 127); if (re <= 0) return s << 31;\n"
    "    return (s << 31) | (b & 0x7fffffu) | ((uint32_t)re << 23); }\n"
    "static inline int XCMPD(uint64_t ua, uint64_t ub, int p) { double a = FD(ua), b = FD(ub); int un = a != a || b != b;\n"
    "    switch (p) { case 0: return !un && a == b; case 1: return !un && a < b; case 2: return !un && a <= b;\n"
    "    case 3: return un; case 4: return un || a != b; case 5: return un || !(a < b); case 6: return un || !(a <= b); default: return !un; } }\n"
    "static inline uint32_t XH2F(uint16_t h) { uint32_t s = (uint32_t)(h & 0x8000) << 16, e = (h >> 10) & 0x1f, m = h & 0x3ff;\n"
    "    if (e == 0x1f) return s | 0x7f800000u | (m << 13) | (m ? 0x400000u : 0); if (e == 0) { if (!m) return s; while (!(m & 0x400)) { m <<= 1; --e; } ++e; m &= 0x3ff; }\n"
    "    return s | ((e + 112) << 23) | (m << 13); }\n"
    "/* SSE4.2 string compare (Intel SDM PCMPxSTRx): imm bits 0-1 format, 2-3 aggregation, 4-5 polarity */\n"
    "static inline int XILEN(const uint32_t *v, int words) { if (words) { const uint16_t *w = (const uint16_t *)v; for (int i = 0; i < 8; ++i) if (!w[i]) return i; return 8; }\n"
    "    const uint8_t *b = (const uint8_t *)v; for (int i = 0; i < 16; ++i) if (!b[i]) return i; return 16; }\n"
    "static inline int XELEN(int64_t l, int n) { if (l < 0) l = -l; return l > n ? n : (int)l; }\n"
    "static inline int XEL(const uint32_t *v, int i, int fmt) { switch (fmt) { case 0: return ((const uint8_t *)v)[i]; case 1: return ((const uint16_t *)v)[i];\n"
    "    case 2: return ((const int8_t *)v)[i]; default: return ((const int16_t *)v)[i]; } }\n"
    "static inline uint32_t XPCMPSTR(const uint32_t *A, const uint32_t *B, int la, int lb, int imm, int *fl) {\n"
    "    const int fmt = imm & 3, n = (imm & 1) ? 8 : 16, agg = (imm >> 2) & 3, pol = (imm >> 4) & 3; uint32_t r1 = 0;\n"
    "    for (int j = 0; j < n; ++j) { int r = 0;\n"
    "        if (agg == 0) { if (j < lb) for (int i = 0; i < la; ++i) if (XEL(A, i, fmt) == XEL(B, j, fmt)) { r = 1; break; } }\n"
    "        else if (agg == 1) { if (j < lb) for (int i = 0; i + 1 < la; i += 2) { int v = XEL(B, j, fmt); if (v >= XEL(A, i, fmt) && v <= XEL(A, i + 1, fmt)) { r = 1; break; } } }\n"
    "        else if (agg == 2) r = (j < la && j < lb) ? XEL(A, j, fmt) == XEL(B, j, fmt) : (j >= la && j >= lb);\n"
    "        else { r = 1; for (int k = 0; k < la && j + k < n; ++k) { if (j + k >= lb || XEL(A, k, fmt) != XEL(B, j + k, fmt)) { r = 0; break; } } }\n"
    "        r1 |= (uint32_t)r << j; }\n"
    "    const uint32_t all = (1u << n) - 1, valid = (lb >= 32 ? ~0u : ((1u << lb) - 1)); uint32_t r2;\n"
    "    if (pol == 1) r2 = ~r1 & all; else if (pol == 3) r2 = (r1 ^ valid) & all; else r2 = r1;\n"
    "    fl[0] = r2 != 0; fl[1] = lb < n; fl[2] = la < n; fl[3] = r2 & 1; return r2; }\n"
    "static inline uint16_t XF2H(uint32_t f, int rm) { uint32_t s = (f >> 16) & 0x8000, e = (f >> 23) & 0xff, m = f & 0x7fffff;\n"
    "    if (e == 0xff) return (uint16_t)(s | 0x7c00 | (m ? 0x200 | (m >> 13) : 0));\n"
    "    int ne = (int)e - 127 + 15; if (ne >= 31) return (uint16_t)(s | ((rm == 0 || (rm == 1 && s) || (rm == 2 && !s)) ? 0x7c00 : 0x7bff));\n"
    "    uint32_t mm = m | (e ? 0x800000u : 0); int sh = ne > 0 ? 13 : 14 - ne; if (sh > 24) return (uint16_t)s;\n"
    "    uint32_t q = mm >> sh, rem = mm & ((1u << sh) - 1), half = 1u << (sh - 1);\n"
    "    int up = rm == 0 ? (rem > half || (rem == half && (q & 1))) : rm == 1 ? (s && rem) : rm == 2 ? (!s && rem) : 0;\n"
    "    q += up; uint32_t h = ne > 0 ? ((uint32_t)ne << 10) + (q & 0x7ff) - 0x400 + ((q >> 10) & 1 ? 0x400 : 0x400) : q;\n"
    "    if (ne > 0) h = ((uint32_t)ne << 10) + q - 0x400; return (uint16_t)(s | h); }\n"
    "static inline uint64_t XCVTT64(float f) { return (f != f || f >= 9223372036854775808.0f || f < -9223372036854775808.0f) ? 0x8000000000000000ull : (uint64_t)(int64_t)f; }\n"
    ;
