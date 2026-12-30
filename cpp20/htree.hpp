// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "inode.hpp"

namespace ext2 {
// HTree major hashes, versions 0..2 with signed bytes, 3..5 with unsigned.
// A low bit on an index boundary continues a collision from the prior leaf.
class DirectoryHash {
    U32 version;
    U32 initial[4]{0x67452301,0xefcdab89,0x98badcfe,0x10325476};
    U32 octet(char c) const { return version<3 ? U32(int8_t(c)) : U32(Byte(c)); }
    static void tea(U32 *state,const U32 *w) {
        U32 x=state[0],y=state[1],sum=0;
        for (unsigned round=0;round<16;++round) {
            sum+=0x9e3779b9;
            x+=((y<<4)+w[0])^(y+sum)^((y>>5)+w[1]);
            y+=((x<<4)+w[2])^(x+sum)^((x>>5)+w[3]);
        }
        state[0]+=x;
        state[1]+=y;
    }
    static void halfMd4(U32 *state,const U32 *w) {
        constexpr Byte order[3][8]={{0,1,2,3,4,5,6,7},{1,3,5,7,0,2,4,6},{3,7,2,6,1,5,0,4}};
        constexpr Byte shift[3][4]={{3,7,11,19},{3,5,9,13},{3,9,11,15}};
        constexpr U32 offset[]{0,0x5a827999,0x6ed9eba1};
        U32 s[4];
        memcpy(s,state,sizeof(s));
        for (U32 pass=0;pass<3;++pass) for (U32 i=0;i<8;++i) {
            U32 j=(8-i)%4,b=s[(j+1)%4],c=s[(j+2)%4],d=s[(j+3)%4];
            U32 f=pass==0 ? (b&c)|(~b&d) : pass==1 ? (b&c)|(c&d)|(b&d) : b^c^d;
            U32 word=s[j]+f+w[order[pass][i]]+offset[pass];
            U32 r=shift[pass][i%4];
            s[j]=(word<<r)|(word>>(32-r));
        }
        for (U32 i=0;i<4;++i) state[i]+=s[i];
    }
public:
    DirectoryHash(const Byte *sb,U32 algorithm):version(algorithm) {
        if (version<3 && (u32(sb+352)&2)) version+=3;
        if (u32(sb+236)|u32(sb+240)|u32(sb+244)|u32(sb+248))
            for (U32 i=0;i<4;++i) initial[i]=u32(sb+236+4*i);
    }
    U32 major(const char *name,U32 len) const {
        if (!(version%3)) {
            U32 a=0x12a3fe2d,b=0x37abe8f9;
            for (U32 i=0;i<len;++i) {
                U32 h=b+(a^(octet(name[i])*7152373u));
                if (h>>31) h-=0x7fffffff;
                b=a; a=h;
            }
            return a<<1;
        }
        U32 state[4];
        memcpy(state,initial,sizeof(state));
        bool md=version%3==1;
        for (U32 pos=0;pos<len;) {
            U32 pad=(len-pos)*0x01010101u,words[8];
            for (U32 i=0;i<(md ? 8u : 4u);++i) {
                words[i]=pad;
                for (U32 j=0;j<4 && pos<len;++j) words[i]=(words[i]<<8)+octet(name[pos++]);
            }
            if (md) halfMd4(state,words);
            else tea(state,words);
        }
        return state[md ? 1 : 0]&~1u;
    }
};
} // namespace ext2

