package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerPlan.Unsupported;
import java.io.ByteArrayOutputStream;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * A small assembler for 32-bit x86 in the notation of Cheat Engine: numbers are hexadecimal, "#" marks decimal ones and
 * "(float)" a float. It knows the instructions that game scripts use. Everything else is refused with its name, because a
 * wrong guess here would change the game's code in a way nobody intended.
 */
final class TrainerAsm {
    /** Gives names their addresses. */
    interface Names {
        /** Address of the name, null when it is unknown. */
        Long find(String name) throws Unsupported;

        /** The name is a label further down, so its distance is not known on the first pass. */
        boolean later(String name);
    }

    private static final int REG = 1;
    private static final int XMM = 2;
    private static final int MMX = 3;
    private static final int ST = 4;
    private static final int IMM = 5;
    private static final int MEM = 6;
    private static final int SEG = 7;

    private static final int SHORT = 1;
    private static final int NEAR = 2;

    static final class Op {
        int kind;
        int reg;
        /** Bytes: of the register, or of the memory when the text says so, else 0. */
        int size;
        long value;
        /** The value comes from a name. Such values always take 32 bits, so the length never depends on an address. */
        boolean named;
        boolean later;
        int base = -1;
        int index = -1;
        int scale = 1;
        int segment = -1;
        int distance;
    }

    private static final class Form {
        String[] ops;
        int[] code;
        /** 66 in front: the 16-bit version of an instruction. */
        boolean word;
        int prefix = -1;
        /** -1: no operand byte, 0-7: fixed register field, 8: the register operand goes there. */
        int field = -1;
        boolean plusReg;
        String imm;
    }

    private static final Map<String, List<Form>> FORMS = new HashMap<>();
    private static final String[] R32 = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    private static final String[] R16 = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
    private static final String[] R8 = {"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"};
    private static final String[] SEGS = {"es", "cs", "ss", "ds", "fs", "gs"};
    private static final int[] SEG_PREFIX = {0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65};
    private static final String[] CC = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};
    private static final String[][] CC_MORE = {
        {"c", "2"}, {"nae", "2"}, {"nb", "3"}, {"nc", "3"}, {"z", "4"}, {"nz", "5"}, {"na", "6"}, {"nbe", "7"},
        {"pe", "10"}, {"po", "11"}, {"nge", "12"}, {"nl", "13"}, {"ng", "14"}, {"nle", "15"},
    };

    /**
     * "name operands|code". "v" stands for the 32-bit and the 16-bit version. In the code, "/r" and "/0" to "/7" are the
     * operand byte, "+r" adds the register to the last byte, "ib", "iw", "iv" are numbers, "rb" and "rd" distances.
     */
    private static final String TABLE =
            "mov r32,rm32|8B /r;mov al,o8|A0;mov ax_,ov|A1;mov o8,al|A2;mov ov,ax_|A3;mov rm8,r8|88 /r;mov rmv,rv|89 /r;mov r8,rm8|8A /r;"
            + "mov rv,rmv|8B /r;mov r8,i8|B0 +r ib;mov rv,iv|B8 +r iv;mov rm8,i8|C6 /0 ib;mov rmv,iv|C7 /0 iv;"
            + "mov rm16,sr|8C /r;mov sr,rm16|8E /r;"
            + "test rm8,r8|84 /r;test rmv,rv|85 /r;test al,i8|A8 ib;test ax_,iv|A9 iv;test rm8,i8|F6 /0 ib;test rmv,iv|F7 /0 iv;"
            + "test r8,rm8|84 /r;test rv,rmv|85 /r;"
            + "xchg ax_,rv|90 +r;xchg rv,ax_|90 +r;xchg rm8,r8|86 /r;xchg rmv,rv|87 /r;xchg r8,rm8|86 /r;xchg rv,rmv|87 /r;"
            + "lea rv,m|8D /r;"
            + "movzx rv,rm8|0F B6 /r;movzx r32,rm16|0F B7 /r;movsx rv,rm8|0F BE /r;movsx r32,rm16|0F BF /r;"
            + "inc rv|40 +r;inc rm8|FE /0;inc rmv|FF /0;dec rv|48 +r;dec rm8|FE /1;dec rmv|FF /1;"
            + "not rm8|F6 /2;not rmv|F7 /2;neg rm8|F6 /3;neg rmv|F7 /3;mul rm8|F6 /4;mul rmv|F7 /4;"
            + "imul rm8|F6 /5;imul rmv|F7 /5;div rm8|F6 /6;div rmv|F7 /6;idiv rm8|F6 /7;idiv rmv|F7 /7;"
            + "imul rv,rmv|0F AF /r;imul rv,rmv,s8|6B /r ib;imul rv,rmv,iv|69 /r iv;imul rv,s8|6B /r ib;imul rv,iv|69 /r iv;"
            + "shld rmv,rv,i8|0F A4 /r ib;shld rmv,rv,cl|0F A5 /r;shrd rmv,rv,i8|0F AC /r ib;shrd rmv,rv,cl|0F AD /r;"
            + "push r32|50 +r;push r16|66 50 +r;push s8|6A ib;push i32|68 iv;push rm32|FF /6;push rm16|66 FF /6;"
            + "pop r32|58 +r;pop r16|66 58 +r;pop rm32|8F /0;pop rm16|66 8F /0;"
            + "pushad|60;popad|61;pusha|60;popa|61;pushaw|66 60;popaw|66 61;"
            + "pushfd|9C;popfd|9D;pushf|9C;popf|9D;pushfw|66 9C;popfw|66 9D;"
            + "jmp rb|EB rb;jmp rd|E9 rd;jmp rm32|FF /4;call rd|E8 rd;call rm32|FF /2;"
            + "loop rb|E2 rb;loope rb|E1 rb;loopz rb|E1 rb;loopne rb|E0 rb;loopnz rb|E0 rb;jecxz rb|E3 rb;jcxz rb|67 E3 rb;"
            + "ret|C3;ret i16|C2 iw;retn|C3;retn i16|C2 iw;leave|C9;nop|90;nop rmv|0F 1F /0;int3|CC;int i8|CD ib;"
            + "cdq|99;cwd|66 99;cwde|98;cbw|66 98;sahf|9E;lahf|9F;cld|FC;std|FD;clc|F8;stc|F9;cmc|F5;"
            + "xlatb|D7;cpuid|0F A2;rdtsc|0F 31;ud2|0F 0B;emms|0F 77;pause|F3 90;"
            + "movsb|A4;movsw|66 A5;stosb|AA;stosw|66 AB;stosd|AB;lodsb|AC;lodsw|66 AD;lodsd|AD;"
            + "scasb|AE;scasw|66 AF;scasd|AF;cmpsb|A6;cmpsw|66 A7;"
            + "bt rmv,rv|0F A3 /r;bt rmv,i8|0F BA /4 ib;bts rmv,rv|0F AB /r;bts rmv,i8|0F BA /5 ib;"
            + "btr rmv,rv|0F B3 /r;btr rmv,i8|0F BA /6 ib;btc rmv,rv|0F BB /r;btc rmv,i8|0F BA /7 ib;"
            + "bsf rv,rmv|0F BC /r;bsr rv,rmv|0F BD /r;bswap r32|0F C8 +r;popcnt rv,rmv|F3* 0F B8 /r;"
            + "xadd rm8,r8|0F C0 /r;xadd rmv,rv|0F C1 /r;cmpxchg rm8,r8|0F B0 /r;cmpxchg rmv,rv|0F B1 /r;cmpxchg8b m64|0F C7 /1;"
            /* x87 */
            + "fld m32|D9 /0;fld m64|DD /0;fld m80|DB /5;fld st|D9 C0 +r;fst m32|D9 /2;fst m64|DD /2;fst st|DD D0 +r;"
            + "fstp m32|D9 /3;fstp m64|DD /3;fstp m80|DB /7;fstp st|DD D8 +r;"
            + "fild m32|DB /0;fild m16|DF /0;fild m64|DF /5;fist m32|DB /2;fist m16|DF /2;"
            + "fistp m32|DB /3;fistp m16|DF /3;fistp m64|DF /7;fisttp m32|DB /1;fisttp m16|DF /1;fisttp m64|DD /1;"
            + "fchs|D9 E0;fabs|D9 E1;ftst|D9 E4;fxam|D9 E5;fld1|D9 E8;fldl2t|D9 E9;fldl2e|D9 EA;fldpi|D9 EB;fldlg2|D9 EC;"
            + "fldln2|D9 ED;fldz|D9 EE;f2xm1|D9 F0;fyl2x|D9 F1;fptan|D9 F2;fpatan|D9 F3;fxtract|D9 F4;fprem1|D9 F5;"
            + "fdecstp|D9 F6;fincstp|D9 F7;fprem|D9 F8;fyl2xp1|D9 F9;fsqrt|D9 FA;fsincos|D9 FB;frndint|D9 FC;fscale|D9 FD;"
            + "fsin|D9 FE;fcos|D9 FF;fnop|D9 D0;fwait|9B;wait|9B;finit|9B DB E3;fninit|DB E3;fclex|9B DB E2;fnclex|DB E2;"
            + "fxch|D9 C9;fxch st|D9 C8 +r;ffree st|DD C0 +r;"
            + "fcom m32|D8 /2;fcom m64|DC /2;fcom st|D8 D0 +r;fcom|D8 D1;fcomp m32|D8 /3;fcomp m64|DC /3;fcomp st|D8 D8 +r;"
            + "fcomp|D8 D9;fcompp|DE D9;fucom st|DD E0 +r;fucom|DD E1;fucomp st|DD E8 +r;fucomp|DD E9;fucompp|DA E9;"
            + "fcomi st0,st|DB F0 +r;fcomi st|DB F0 +r;fcomip st0,st|DF F0 +r;fcomip st|DF F0 +r;"
            + "fucomi st0,st|DB E8 +r;fucomi st|DB E8 +r;fucomip st0,st|DF E8 +r;fucomip st|DF E8 +r;"
            + "ficom m32|DA /2;ficom m16|DE /2;ficomp m32|DA /3;ficomp m16|DE /3;"
            + "fnstsw ax|DF E0;fnstsw m16|DD /7;fstsw ax|9B DF E0;fstsw m16|9B DD /7;fnstcw m16|D9 /7;fstcw m16|9B D9 /7;"
            + "fldcw m16|D9 /5;fnstenv m|D9 /6;fstenv m|9B D9 /6;fldenv m|D9 /4;fnsave m|DD /6;fsave m|9B DD /6;frstor m|DD /4;"
            + "fxsave m|0F AE /0;fxrstor m|0F AE /1;ldmxcsr m32|0F AE /2;stmxcsr m32|0F AE /3;"
            /* SSE */
            + "movss x,x32|F3 0F 10 /r;movss m32,x|F3 0F 11 /r;movsd|A5;movsd x,x64|F2 0F 10 /r;movsd m64,x|F2 0F 11 /r;"
            + "movaps x,x128|0F 28 /r;movaps m128,x|0F 29 /r;movups x,x128|0F 10 /r;movups m128,x|0F 11 /r;"
            + "movapd x,x128|66 0F 28 /r;movapd m128,x|66 0F 29 /r;movupd x,x128|66 0F 10 /r;movupd m128,x|66 0F 11 /r;"
            + "movdqa x,x128|66 0F 6F /r;movdqa m128,x|66 0F 7F /r;movdqu x,x128|F3 0F 6F /r;movdqu m128,x|F3 0F 7F /r;"
            + "movd x,rm32|66 0F 6E /r;movd rm32,x|66 0F 7E /r;movd mm,rm32|0F 6E /r;movd rm32,mm|0F 7E /r;"
            + "movq x,x64|F3 0F 7E /r;movq m64,x|66 0F D6 /r;movq mm,mm64|0F 6F /r;movq m64,mm|0F 7F /r;"
            + "movhlps x,x|0F 12 /r;movlhps x,x|0F 16 /r;movlps x,m64|0F 12 /r;movlps m64,x|0F 13 /r;"
            + "movhps x,m64|0F 16 /r;movhps m64,x|0F 17 /r;movlpd x,m64|66 0F 12 /r;movlpd m64,x|66 0F 13 /r;"
            + "movhpd x,m64|66 0F 16 /r;movhpd m64,x|66 0F 17 /r;lddqu x,m128|F2 0F F0 /r;movddup x,x64|F2 0F 12 /r;"
            + "movshdup x,x128|F3 0F 16 /r;movsldup x,x128|F3 0F 12 /r;movntps m128,x|0F 2B /r;"
            + "movmskps r32,x|0F 50 /r;movmskpd r32,x|66 0F 50 /r;pmovmskb r32,x|66 0F D7 /r;"
            + "ucomiss x,x32|0F 2E /r;comiss x,x32|0F 2F /r;ucomisd x,x64|66 0F 2E /r;comisd x,x64|66 0F 2F /r;"
            + "cvtsi2ss x,rm32|F3 0F 2A /r;cvtsi2sd x,rm32|F2 0F 2A /r;cvtss2si r32,x32|F3 0F 2D /r;cvtsd2si r32,x64|F2 0F 2D /r;"
            + "cvttss2si r32,x32|F3 0F 2C /r;cvttsd2si r32,x64|F2 0F 2C /r;cvtss2sd x,x32|F3 0F 5A /r;cvtsd2ss x,x64|F2 0F 5A /r;"
            + "cvtps2pd x,x64|0F 5A /r;cvtpd2ps x,x128|66 0F 5A /r;cvtdq2ps x,x128|0F 5B /r;cvtps2dq x,x128|66 0F 5B /r;"
            + "cvttps2dq x,x128|F3 0F 5B /r;cvtdq2pd x,x64|F3 0F E6 /r;cvttpd2dq x,x128|66 0F E6 /r;"
            + "shufps x,x128,i8|0F C6 /r ib;shufpd x,x128,i8|66 0F C6 /r ib;pshufd x,x128,i8|66 0F 70 /r ib;"
            + "pshufhw x,x128,i8|F3 0F 70 /r ib;pshuflw x,x128,i8|F2 0F 70 /r ib;"
            + "cmpss x,x32,i8|F3 0F C2 /r ib;cmpsd|A7;cmpsd x,x64,i8|F2 0F C2 /r ib;cmpps x,x128,i8|0F C2 /r ib;"
            + "cmppd x,x128,i8|66 0F C2 /r ib;pinsrw x,rm32,i8|66 0F C4 /r ib;pextrw r32,x,i8|66 0F C5 /r ib;"
            + "psllw x,i8|66 0F 71 /6 ib;pslld x,i8|66 0F 72 /6 ib;psllq x,i8|66 0F 73 /6 ib;pslldq x,i8|66 0F 73 /7 ib;"
            + "psrlw x,i8|66 0F 71 /2 ib;psrld x,i8|66 0F 72 /2 ib;psrlq x,i8|66 0F 73 /2 ib;psrldq x,i8|66 0F 73 /3 ib;"
            + "psraw x,i8|66 0F 71 /4 ib;psrad x,i8|66 0F 72 /4 ib;prefetchnta m|0F 18 /0;prefetcht0 m|0F 18 /1;"
            + "haddps x,x128|F2 0F 7C /r;haddpd x,x128|66 0F 7C /r;roundss x,x32,i8|66 0F 3A 0A /r ib;"
            + "roundsd x,x64,i8|66 0F 3A 0B /r ib;insertps x,x32,i8|66 0F 3A 21 /r ib;pmulld x,x128|66 0F 38 40 /r;"
            + "sfence|0F AE F8;lfence|0F AE E8;mfence|0F AE F0";

    /** One operation in the four usual kinds: name, second opcode byte, kinds (s = ss, d = sd, p = ps, q = pd). */
    private static final String[][] SSE = {
        {"add", "58", "sdpq"}, {"mul", "59", "sdpq"}, {"sub", "5C", "sdpq"}, {"min", "5D", "sdpq"}, {"div", "5E", "sdpq"},
        {"max", "5F", "sdpq"}, {"sqrt", "51", "sdpq"}, {"rsqrt", "52", "sp"}, {"rcp", "53", "sp"}, {"and", "54", "pq"},
        {"andn", "55", "pq"}, {"or", "56", "pq"}, {"xor", "57", "pq"}, {"unpckl", "14", "pq"}, {"unpckh", "15", "pq"},
    };
    private static final String INTEGER = "punpcklbw 60;punpcklwd 61;punpckldq 62;packsswb 63;pcmpgtb 64;pcmpgtw 65;pcmpgtd 66;"
            + "packuswb 67;punpckhbw 68;punpckhwd 69;punpckhdq 6A;packssdw 6B;punpcklqdq 6C;punpckhqdq 6D;pcmpeqb 74;"
            + "pcmpeqw 75;pcmpeqd 76;psrlw D1;psrld D2;psrlq D3;paddq D4;pmullw D5;psubusb D8;psubusw D9;pminub DA;pand DB;"
            + "paddusb DC;paddusw DD;pmaxub DE;pandn DF;pavgb E0;psraw E1;psrad E2;pavgw E3;pmulhuw E4;pmulhw E5;psubsb E8;"
            + "psubsw E9;pminsw EA;por EB;paddsb EC;paddsw ED;pmaxsw EE;pxor EF;psllw F1;pslld F2;psllq F3;pmuludq F4;"
            + "pmaddwd F5;psadbw F6;psubb F8;psubw F9;psubd FA;psubq FB;paddb FC;paddw FD;paddd FE";
    private static final String[] COMPARE = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};

    static {
        for (String line : TABLE.split(";")) form(line);
        String[] alu = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
        for (int i = 0; i < 8; i++) {
            String n = alu[i];
            form(n + " rm8,r8|" + h(i * 8) + " /r");
            form(n + " rmv,rv|" + h(i * 8 + 1) + " /r");
            form(n + " r8,rm8|" + h(i * 8 + 2) + " /r");
            form(n + " rv,rmv|" + h(i * 8 + 3) + " /r");
            form(n + " al,i8|" + h(i * 8 + 4) + " ib");
            form(n + " rmv,s8|83 /" + i + " ib");
            form(n + " ax_,iv|" + h(i * 8 + 5) + " iv");
            form(n + " rm8,i8|80 /" + i + " ib");
            form(n + " rmv,iv|81 /" + i + " iv");
        }
        String[] shift = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar"};
        for (int i = 0; i < 8; i++) {
            int f = i == 6 ? 4 : i;
            form(shift[i] + " rm8,1|D0 /" + f);
            form(shift[i] + " rmv,1|D1 /" + f);
            form(shift[i] + " rm8,cl|D2 /" + f);
            form(shift[i] + " rmv,cl|D3 /" + f);
            form(shift[i] + " rm8,i8|C0 /" + f + " ib");
            form(shift[i] + " rmv,i8|C1 /" + f + " ib");
        }
        for (int i = 0; i < 16; i++) condition(CC[i], i);
        for (String[] m : CC_MORE) condition(m[0], Integer.parseInt(m[1]));
        String[] fpu = {"fadd", "fmul", "fsub", "fsubr", "fdiv", "fdivr"};
        int[] reg = {0, 1, 4, 5, 6, 7};
        /* The two halves of the instruction set disagree about which of the pair is the reversed one. */
        int[] back = {0xC0, 0xC8, 0xE8, 0xE0, 0xF8, 0xF0};
        for (int i = 0; i < 6; i++) {
            String n = fpu[i];
            form(n + " m32|D8 /" + reg[i]);
            form(n + " m64|DC /" + reg[i]);
            form(n + " st0,st|D8 " + h(0xC0 + reg[i] * 8) + " +r");
            form(n + " st,st0|DC " + h(back[i]) + " +r");
            form(n + " st|D8 " + h(0xC0 + reg[i] * 8) + " +r");
            form(n + "|DE " + h(back[i] + 1));
            form(n + "p st,st0|DE " + h(back[i]) + " +r");
            form(n + "p st|DE " + h(back[i]) + " +r");
            form(n + "p|DE " + h(back[i] + 1));
            form("fi" + n.substring(1) + " m32|DA /" + reg[i]);
            form("fi" + n.substring(1) + " m16|DE /" + reg[i]);
        }
        for (int i = 0; i < 4; i++) {
            String[] cc = {"b", "e", "be", "u"};
            form("fcmov" + cc[i] + " st0,st|DA " + h(0xC0 + i * 8) + " +r");
            form("fcmovn" + cc[i] + " st0,st|DB " + h(0xC0 + i * 8) + " +r");
        }
        for (String[] s : SSE) {
            String c = s[2];
            if (c.indexOf('s') >= 0) form(s[0] + "ss x,x32|F3 0F " + s[1] + " /r");
            if (c.indexOf('d') >= 0) form(s[0] + "sd x,x64|F2 0F " + s[1] + " /r");
            if (c.indexOf('p') >= 0) form(s[0] + "ps x,x128|0F " + s[1] + " /r");
            if (c.indexOf('q') >= 0) form(s[0] + "pd x,x128|66 0F " + s[1] + " /r");
        }
        for (String s : INTEGER.split(";")) form(s.replace(" ", " x,x128|66 0F ") + " /r");
    }

    private TrainerAsm() {
    }

    private static String h(int v) {
        return String.format(Locale.ROOT, "%02X", v);
    }

    private static void condition(String cc, int i) {
        form("j" + cc + " rb|" + h(0x70 + i) + " rb");
        form("j" + cc + " rd|0F " + h(0x80 + i) + " rd");
        form("set" + cc + " rm8|0F " + h(0x90 + i) + " /0");
        form("cmov" + cc + " rv,rmv|0F " + h(0x40 + i) + " /r");
    }

    private static void form(String line) {
        int bar = line.indexOf('|');
        String left = line.substring(0, bar);
        String code = line.substring(bar + 1);
        int sp = left.indexOf(' ');
        String name = sp < 0 ? left : left.substring(0, sp);
        String ops = sp < 0 ? "" : left.substring(sp + 1);
        /* "rv", "rmv", "iv", "ov" and "ax_" exist in two sizes. */
        boolean both = ops.contains("v") || ops.contains("ax_");
        add(name, ops.replace("rmv", "rm32").replace("rv", "r32").replace("iv", "i32").replace("ov", "o32")
                .replace("ax_", "eax"), code, false);
        if (both) {
            add(name, ops.replace("rmv", "rm16").replace("rv", "r16").replace("iv", "i16").replace("ov", "o16")
                    .replace("ax_", "ax"), code.replace("iv", "iw"), true);
        }
    }

    private static void add(String name, String ops, String code, boolean word) {
        Form f = new Form();
        f.ops = ops.isEmpty() ? new String[0] : ops.split(",");
        f.word = word;
        List<Integer> bytes = new ArrayList<>();
        for (String c : code.split(" ")) {
            if (c.equals("/r")) f.field = 8;
            else if (c.charAt(0) == '/') f.field = c.charAt(1) - '0';
            else if (c.equals("+r")) f.plusReg = true;
            else if (c.length() == 2 && "ib iw iv rb rd".contains(c)) f.imm = c;
            else if (c.endsWith("*")) f.prefix = Integer.parseInt(c.substring(0, 2), 16);
            else bytes.add(Integer.parseInt(c, 16));
        }
        f.code = new int[bytes.size()];
        for (int i = 0; i < f.code.length; i++) f.code[i] = bytes.get(i);
        List<Form> list = FORMS.get(name);
        if (list == null) FORMS.put(name, list = new ArrayList<>());
        list.add(f);
    }

    static boolean knows(String mnemonic) {
        return FORMS.containsKey(mnemonic);
    }

    /** Assembles one instruction. Its length depends on the text and on Names.later() only, not on unknown addresses. */
    static byte[] assemble(String line, long at, Names names) throws Unsupported {
        String text = line.trim();
        ByteArrayOutputStream out = new ByteArrayOutputStream(16);
        String name;
        while (true) {
            int e = 0;
            while (e < text.length() && !blank(text.charAt(e))) e++;
            name = text.substring(0, e).toLowerCase(Locale.ROOT);
            text = text.substring(e).trim();
            int prefix;
            switch (name) {
                case "lock": prefix = 0xF0; break;
                case "rep": case "repe": case "repz": prefix = 0xF3; break;
                case "repne": case "repnz": prefix = 0xF2; break;
                default: prefix = -1; break;
            }
            if (prefix < 0) break;
            if (text.isEmpty()) throw new Unsupported("The script has a line that is not complete: \"" + shown(line) + "\".");
            out.write(prefix);
        }
        if (name.equals("nop") && !text.isEmpty() && hexNumber(text) >= 0) {
            long n = hexNumber(text);
            if (n > 4096) throw new Unsupported("The script asks for too many empty instructions.");
            for (int i = 0; i < n; i++) out.write(0x90);
            return out.toByteArray();
        }
        boolean compare = name.length() >= 7 && name.startsWith("cmp") && FORMS.containsKey("cmp" + name.substring(name.length() - 2));
        if (!FORMS.containsKey(name) && !compare) {
            throw new Unsupported("The script uses an instruction that is not known here: \"" + shown(name) + "\".");
        }
        List<Op> ops = new ArrayList<>();
        if (!text.isEmpty()) for (String s : split(text)) ops.add(operand(s, names, line));
        for (int i = 0; i < COMPARE.length; i++) {
            /* cmpltss x,y is a short way to write cmpss x,y,1 */
            if (name.length() == 5 + COMPARE[i].length() && name.startsWith("cmp" + COMPARE[i]) && ops.size() == 2) {
                name = "cmp" + name.substring(name.length() - 2);
                Op o = new Op();
                o.kind = IMM;
                o.value = i;
                ops.add(o);
            }
        }
        List<Form> forms = FORMS.get(name);
        if (forms == null) throw new Unsupported("The script uses an instruction that is not known here: \"" + shown(name) + "\".");
        for (Form f : forms) {
            byte[] b = encode(f, ops, at + out.size());
            if (b == null) continue;
            out.write(b, 0, b.length);
            return out.toByteArray();
        }
        throw new Unsupported("The script has a line that cannot be translated: \"" + shown(line) + "\".");
    }

    private static String shown(String s) {
        return TrainerPlan.clean(s, 60).replace('"', '\'');
    }

    private static boolean blank(char c) {
        return c <= ' ';
    }

    /** Splits at commas outside of brackets and quotes. */
    static List<String> split(String s) {
        List<String> out = new ArrayList<>();
        int depth = 0;
        char quote = 0;
        int from = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (quote != 0) {
                if (c == quote) quote = 0;
            } else if (c == '\'' || c == '"') {
                quote = c;
            } else if (c == '[' || c == '(') {
                depth++;
            } else if (c == ']' || c == ')') {
                depth--;
            } else if (c == ',' && depth <= 0) {
                out.add(s.substring(from, i).trim());
                from = i + 1;
            }
        }
        out.add(s.substring(from).trim());
        return out;
    }

    private static int find(String[] list, String s) {
        for (int i = 0; i < list.length; i++) if (list[i].equals(s)) return i;
        return -1;
    }

    private static Op operand(String text, Names names, String line) throws Unsupported {
        Op o = new Op();
        String s = text.trim();
        String low = s.toLowerCase(Locale.ROOT);
        if (low.isEmpty()) throw new Unsupported("The script has a line that is not complete: \"" + shown(line) + "\".");
        int r = find(R32, low);
        if (r >= 0) return register(o, REG, r, 4);
        r = find(R16, low);
        if (r >= 0) return register(o, REG, r, 2);
        r = find(R8, low);
        if (r >= 0) return register(o, REG, r, 1);
        r = find(SEGS, low);
        if (r >= 0) return register(o, SEG, r, 2);
        if (low.matches("xmm[0-7]")) return register(o, XMM, low.charAt(3) - '0', 16);
        if (low.matches("mm[0-7]")) return register(o, MMX, low.charAt(2) - '0', 8);
        if (low.equals("st")) return register(o, ST, 0, 10);
        if (low.matches("st *\\( *[0-7] *\\)|st[0-7]")) {
            return register(o, ST, low.replaceAll("[^0-7]", "").charAt(0) - '0', 10);
        }
        for (boolean more = true; more;) {
            more = false;
            String[] words = {"short ", "long ", "near ", "far ", "byte ", "word ", "dword ", "qword ", "tword ", "tbyte ",
                "oword ", "dqword ", "xmmword ", "ptr "};
            int[] size = {0, 0, 0, 0, 1, 2, 4, 8, 10, 10, 16, 16, 16, 0};
            for (int i = 0; i < words.length; i++) {
                String w = words[i];
                boolean tight = i >= 4 && low.startsWith(w.trim() + "[");
                if (!low.startsWith(w) && !tight) continue;
                if (i == 0) o.distance = SHORT;
                if (i > 0 && i < 4) o.distance = NEAR;
                if (size[i] > 0) o.size = size[i];
                s = s.substring(tight ? w.length() - 1 : w.length()).trim();
                low = s.toLowerCase(Locale.ROOT);
                more = true;
                break;
            }
        }
        if (low.length() > 3 && low.charAt(2) == ':') {
            o.segment = find(SEGS, low.substring(0, 2));
            if (o.segment >= 0) s = s.substring(3).trim();
        }
        if (s.startsWith("[") && s.endsWith("]")) {
            o.kind = MEM;
            memory(o, s.substring(1, s.length() - 1), names);
            return o;
        }
        if (o.size > 0 || o.segment >= 0) {
            throw new Unsupported("The script has a line that cannot be translated: \"" + shown(line) + "\".");
        }
        o.kind = IMM;
        boolean[] named = new boolean[2];
        o.value = number(s, names, named);
        o.named = named[0];
        o.later = named[1];
        return o;
    }

    private static Op register(Op o, int kind, int reg, int size) {
        o.kind = kind;
        o.reg = reg;
        o.size = size;
        return o;
    }

    private static void memory(Op o, String s, Names names) throws Unsupported {
        if (s.indexOf('[') >= 0) {
            throw new Unsupported("The script follows a pointer while it is being switched on, which is not possible here.");
        }
        int i = 0;
        boolean minus = false;
        StringBuilder rest = new StringBuilder();
        List<String> terms = terms(s);
        while (i < terms.size()) {
            String t = terms.get(i++);
            if (t.equals("+")) continue;
            if (t.equals("-")) {
                minus = !minus;
                continue;
            }
            String low = t.toLowerCase(Locale.ROOT);
            int reg = -1;
            int scale = 1;
            int star = low.indexOf('*');
            if (star > 0) {
                String a = low.substring(0, star).trim();
                String b = low.substring(star + 1).trim();
                if (find(R32, a) < 0) {
                    String x = a;
                    a = b;
                    b = x;
                }
                if (find(R32, a) >= 0) {
                    reg = find(R32, a);
                    long n = hexNumber(b);
                    if (n != 1 && n != 2 && n != 4 && n != 8) {
                        throw new Unsupported("The script has an address that x86 does not know: \"" + shown(s) + "\".");
                    }
                    scale = (int) n;
                }
            } else {
                reg = find(R32, low);
            }
            if (reg < 0) {
                rest.append(minus ? "-" : "+").append(t);
            } else if (minus) {
                throw new Unsupported("The script has an address that x86 does not know: \"" + shown(s) + "\".");
            } else if (scale == 1 && o.base < 0) {
                o.base = reg;
            } else if (o.index < 0) {
                o.index = reg;
                o.scale = scale;
            } else {
                throw new Unsupported("The script has an address that x86 does not know: \"" + shown(s) + "\".");
            }
            minus = false;
        }
        if (rest.length() > 0) {
            boolean[] named = new boolean[2];
            o.value = number(rest.toString(), names, named);
            o.named = named[0];
        }
        /* esp cannot be an index, but it can change places with the base. */
        if (o.index == 4) {
            if (o.scale != 1 || o.base == 4) {
                throw new Unsupported("The script has an address that x86 does not know: \"" + shown(s) + "\".");
            }
            o.index = o.base;
            o.base = 4;
        }
    }

    /** Cuts a sum into its parts. Signs come out as parts of their own. */
    private static List<String> terms(String s) {
        List<String> out = new ArrayList<>();
        StringBuilder t = new StringBuilder();
        char quote = 0;
        int depth = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (quote == 0 && depth == 0 && (c == '+' || c == '-')) {
                if (t.toString().trim().length() > 0) out.add(t.toString().trim());
                out.add(String.valueOf(c));
                t.setLength(0);
                continue;
            }
            if (quote != 0 && c == quote) quote = 0;
            else if (quote == 0 && (c == '"' || c == '\'')) quote = c;
            if (quote == 0 && c == '(') depth++;
            if (quote == 0 && c == ')') depth--;
            t.append(c);
        }
        if (t.toString().trim().length() > 0) out.add(t.toString().trim());
        return out;
    }

    /** Value of a hexadecimal number of up to 16 digits, -1 when it is not one. */
    static long hexNumber(String s) {
        String t = s.trim();
        if (t.startsWith("0x") || t.startsWith("0X")) t = t.substring(2);
        else if (t.startsWith("$")) t = t.substring(1);
        if (t.isEmpty() || t.length() > 16) return -1;
        long v = 0;
        for (int i = 0; i < t.length(); i++) {
            int d = Character.digit(t.charAt(i), 16);
            if (d < 0 || t.charAt(i) > 'f') return -1;
            v = v << 4 | d;
        }
        return v < 0 ? -1 : v;
    }

    /** A sum of numbers and names, products included. named[0]: a name was in it, named[1]: a label further down. */
    static long number(String s, Names names, boolean[] named) throws Unsupported {
        String whole = s.trim();
        /* In "(float)-1.5" and "#-10" the sign belongs to the number. */
        if (whole.startsWith("(") || whole.startsWith("#-")) return single(whole, names, named);
        List<String> terms = terms(s);
        long sum = 0;
        boolean minus = false;
        boolean any = false;
        for (String t : terms) {
            if (t.equals("+")) continue;
            if (t.equals("-")) {
                minus = !minus;
                continue;
            }
            long v = 1;
            char first = t.charAt(0);
            if (first == '"' || first == '\'' || first == '(') {
                v = single(t, names, named);
            } else {
                for (String m : t.split("\\*", -1)) v *= single(m.trim(), names, named);
            }
            sum += minus ? -v : v;
            minus = false;
            any = true;
        }
        if (!any) throw new Unsupported("The script has a number that cannot be read: \"" + shown(s) + "\".");
        return sum;
    }

    private static long single(String t, Names names, boolean[] named) throws Unsupported {
        try {
            String low = t.toLowerCase(Locale.ROOT);
            if (low.startsWith("#")) return Long.parseLong(t.substring(1).trim());
            if (low.startsWith("(float)")) return Float.floatToRawIntBits(Float.parseFloat(real(t.substring(7)))) & 0xFFFFFFFFL;
            if (low.startsWith("(double)")) return Double.doubleToRawLongBits(Double.parseDouble(real(t.substring(8))));
            if (low.startsWith("(int)")) return Long.parseLong(t.substring(5).trim());
            if (low.length() > 2 && low.charAt(0) == '\'' && low.endsWith("'") && low.length() <= 6) {
                long v = 0;
                for (int i = low.length() - 2; i > 0; i--) v = v << 8 | t.charAt(i) & 255;
                return v;
            }
        } catch (NumberFormatException e) {
            throw new Unsupported("The script has a number that cannot be read: \"" + shown(t) + "\".");
        }
        String name = t.length() > 2 && t.charAt(0) == '"' && t.endsWith("\"") ? t.substring(1, t.length() - 1) : t;
        Long a = names == null ? null : names.find(name);
        if (a != null) {
            named[0] = true;
            named[1] |= names.later(name);
            return a;
        }
        long v = hexNumber(t);
        if (v >= 0) return v;
        throw new Unsupported("The script uses a name that is not known here: \"" + shown(name) + "\".");
    }

    private static String real(String s) {
        String t = s.trim().replace(',', '.');
        /* "1f" and "0x1p3" are numbers for Java but typing errors in a script. */
        if (!t.matches("[-+]?[0-9]*\\.?[0-9]*([eE][-+]?[0-9]+)?")) throw new NumberFormatException();
        return t;
    }

    private static boolean fits(String want, Op o, boolean sized) {
        switch (want) {
            case "r8": return o.kind == REG && o.size == 1;
            case "r16": return o.kind == REG && o.size == 2;
            case "r32": return o.kind == REG && o.size == 4;
            case "al": return o.kind == REG && o.size == 1 && o.reg == 0;
            case "cl": return o.kind == REG && o.size == 1 && o.reg == 1;
            case "ax": return o.kind == REG && o.size == 2 && o.reg == 0;
            case "eax": return o.kind == REG && o.size == 4 && o.reg == 0;
            case "sr": return o.kind == SEG;
            case "rm8": return o.kind == REG && o.size == 1 || o.kind == MEM && (o.size == 1 || o.size == 0 && sized);
            case "rm16": return o.kind == REG && o.size == 2 || o.kind == MEM && (o.size == 2 || o.size == 0 && sized);
            /* Without a size Cheat Engine takes 32 bits. */
            case "rm32": return o.kind == REG && o.size == 4 || o.kind == MEM && (o.size == 4 || o.size == 0);
            case "m": return o.kind == MEM;
            case "m16": return o.kind == MEM && (o.size == 2 || o.size == 0);
            case "m32": return o.kind == MEM && (o.size == 4 || o.size == 0);
            case "m64": return o.kind == MEM && (o.size == 8 || o.size == 0);
            case "m80": return o.kind == MEM && o.size == 10;
            case "m128": return o.kind == MEM && (o.size == 16 || o.size == 0);
            case "x": return o.kind == XMM;
            case "x32": return o.kind == XMM || o.kind == MEM && (o.size == 4 || o.size == 0);
            case "x64": return o.kind == XMM || o.kind == MEM && (o.size == 8 || o.size == 0);
            case "x128": return o.kind == XMM || o.kind == MEM && (o.size == 16 || o.size == 0);
            case "mm": return o.kind == MMX;
            case "mm64": return o.kind == MMX || o.kind == MEM && (o.size == 8 || o.size == 0);
            case "st": return o.kind == ST;
            case "st0": return o.kind == ST && o.reg == 0;
            case "1": return o.kind == IMM && !o.named && o.value == 1;
            case "i8": return o.kind == IMM && !o.named && (o.value >= -128 && o.value <= 255 || top(o.value, 8));
            case "i16": return o.kind == IMM && !o.named && (o.value >= -32768 && o.value <= 65535 || top(o.value, 16));
            case "i32": return o.kind == IMM && o.value >= -0x80000000L && o.value <= 0xFFFFFFFFL;
            case "o8": return o.kind == MEM && o.base < 0 && o.index < 0 && (o.size == 1 || o.size == 0);
            case "o16": return o.kind == MEM && o.base < 0 && o.index < 0 && (o.size == 2 || o.size == 0);
            case "o32": return o.kind == MEM && o.base < 0 && o.index < 0 && (o.size == 4 || o.size == 0);
            case "rb": case "rd": return o.kind == IMM;
            default: return false;
        }
    }

    /** "FFFFFFFF" is how scripts write -1 for smaller sizes, too. */
    private static boolean top(long v, int bits) {
        return v > 0xFFFFFFFFL - (1L << (bits - 1)) && v <= 0xFFFFFFFFL;
    }

    /** 1: goes into the register field, 2: into the operand byte, 3: a number, 0: fixed by the instruction itself. */
    private static int role(String want) {
        switch (want) {
            case "r8": case "r16": case "r32": case "x": case "mm": case "sr": case "st": return 1;
            case "i8": case "i16": case "i32": case "s8": case "rb": case "rd": return 3;
            case "al": case "ax": case "eax": case "cl": case "1": case "st0": return 0;
            default: return 2;
        }
    }

    private static byte[] encode(Form f, List<Op> ops, long at) throws Unsupported {
        int n = ops.size();
        if (f.ops.length != n) return null;
        Op imm = null;
        Op rm = null;
        Op reg = null;
        for (int i = 0; i < n; i++) {
            String want = f.ops[i];
            Op o = ops.get(i);
            if (want.equals("s8")) {
                if (o.kind != IMM || o.named || !small(o.value, f.word)) return null;
            } else {
                /* A register of the same size next to it tells how large the memory is. CL as a counter does not. */
                boolean sized = false;
                for (int k = 0; k < n && want.startsWith("rm"); k++) {
                    String w = f.ops[k];
                    sized |= k != i && w.length() == want.length() - 1 && w.charAt(0) == 'r' && want.endsWith(w.substring(1));
                }
                if (!fits(want, o, sized)) return null;
            }
            switch (role(want)) {
                case 1:
                    if (reg == null && (f.field < 0 || f.field > 7)) reg = o;
                    else rm = o;
                    break;
                case 2: rm = o; break;
                case 3: imm = o; break;
                default: break;
            }
        }
        if (f.imm != null && f.imm.equals("rd") && imm.distance == SHORT) return null;
        if (f.imm != null && f.imm.equals("rb")) {
            boolean only = shortOnly(f);
            /* Cheat Engine gives jumps to labels further down the long form. Scripts count on that length. */
            if (!only && imm.distance != SHORT && (imm.distance == NEAR || imm.later)) return null;
            long d = imm.value - (at + f.code.length + 1);
            if (d < -128 || d > 127) {
                if (!only && imm.distance != SHORT) return null;
                throw new Unsupported("The script has a short jump that is too long.");
            }
        }
        ByteArrayOutputStream out = new ByteArrayOutputStream(16);
        if (rm != null && rm.segment >= 0) out.write(SEG_PREFIX[rm.segment]);
        if (f.word) out.write(0x66);
        if (f.prefix >= 0) out.write(f.prefix);
        for (int i = 0; i < f.code.length; i++) {
            out.write(f.code[i] + (f.plusReg && i == f.code.length - 1 ? reg.reg : 0));
        }
        if (f.field == 8) {
            /* "imul eax,5" names its register once and uses it twice. */
            operandByte(out, reg.reg, rm == null ? reg : rm);
        } else if (f.field >= 0) {
            operandByte(out, f.field, rm);
        } else if (rm != null) {
            le(out, rm.value, 4);
        }
        if (f.imm != null) {
            switch (f.imm) {
                case "ib": le(out, imm.value, 1); break;
                case "iw": le(out, imm.value, 2); break;
                case "iv": le(out, imm.value, 4); break;
                case "rb": le(out, imm.value - (at + out.size() + 1), 1); break;
                default: le(out, imm.value - (at + out.size() + 4), 4); break;
            }
        }
        return out.toByteArray();
    }

    /** Loops and jecxz exist with short distances only. */
    private static boolean shortOnly(Form f) {
        int c = f.code[f.code.length - 1];
        return c >= 0xE0 && c <= 0xE3;
    }

    private static boolean small(long v, boolean word) {
        if (v >= -128 && v <= 127) return true;
        return word ? v >= 0xFF80L && v <= 0xFFFFL : v >= 0xFFFFFF80L && v <= 0xFFFFFFFFL;
    }

    private static void le(ByteArrayOutputStream out, long v, int size) {
        for (int i = 0; i < size; i++) out.write((int) (v >> (8 * i)) & 255);
    }

    private static void operandByte(ByteArrayOutputStream out, int field, Op o) throws Unsupported {
        if (o.kind != MEM) {
            out.write(0xC0 | field << 3 | o.reg);
            return;
        }
        if (o.value < -0x80000000L || o.value > 0xFFFFFFFFL) throw new Unsupported("The script has an address with more than 32 bits.");
        int disp = (int) o.value;
        if (o.base < 0) {
            if (o.index < 0) {
                out.write(field << 3 | 5);
            } else {
                out.write(field << 3 | 4);
                out.write(scale(o.scale) << 6 | o.index << 3 | 5);
            }
            le(out, disp, 4);
            return;
        }
        int mod = o.named ? 2 : disp == 0 && o.base != 5 ? 0 : disp >= -128 && disp <= 127 ? 1 : 2;
        if (o.index >= 0 || o.base == 4) {
            out.write(mod << 6 | field << 3 | 4);
            out.write(scale(o.scale) << 6 | (o.index < 0 ? 4 : o.index) << 3 | o.base);
        } else {
            out.write(mod << 6 | field << 3 | o.base);
        }
        if (mod == 1) out.write(disp & 255);
        if (mod == 2) le(out, disp, 4);
    }

    private static int scale(int s) {
        return s == 8 ? 3 : s == 4 ? 2 : s == 2 ? 1 : 0;
    }
}
