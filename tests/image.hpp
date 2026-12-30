// SPDX-License-Identifier: GPL-3.0-or-later
// A byte-level observer. This file must stay independent of the provider.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using U = std::uint32_t;
using L = std::uint64_t;
using Bytes = std::vector<std::uint8_t>;
using std::string;
constexpr L KiB=1024, MiB=1024*KiB, SB=1024;
[[noreturn]] inline void fail(const string &s) { throw std::runtime_error(s); }
#define NEED(test) do { if (!(test)) fail(string(__FILE__)+":"+std::to_string(__LINE__)+" " #test); } while(0)
#define OK(call) do { int result_=(call); if (result_) fail(string(#call)+" returned "+std::to_string(result_)+" at "+__FILE__+":"+std::to_string(__LINE__)); } while(0)
inline L up(L x,L y) { NEED(y); return x/y+(x%y!=0); }

struct Image {
    Bytes b;
    explicit Image(L n) : b(n) {}
    explicit Image(const string &name) {
        std::ifstream f(name,std::ios::binary|std::ios::ate);
        NEED(f && f.tellg()>0 && L(f.tellg())<=512*MiB);
        b.resize(f.tellg());
        NEED(f.seekg(0).read(reinterpret_cast<char*>(b.data()),b.size()));
    }
    void save(const string &name) const {
        std::ofstream f(name,std::ios::binary|std::ios::trunc);
        NEED(f.write(reinterpret_cast<const char*>(b.data()),b.size()).flush());
    }
    U at(L p,U n=4) const {
        NEED(n<=4 && p<=b.size() && n<=b.size()-p);
        U x=0;
        for (U i=0;i<n;i++) x|=U(b[p+i])<<(i*8);
        return x;
    }
    void put(L p,U x,U n=4) {
        for (U i=0;i<n;i++) b.at(p+i)=std::uint8_t(x>>(8*i));
    }
    U half(L p) const { return at(p,2); }
    void h(L p,U x) { NEED(x<65536); put(p,x,2); }
    void text(L p,const string &s) {
        NEED(p<=b.size() && s.size()<=b.size()-p);
        std::copy(s.begin(),s.end(),b.begin()+p);
    }
    bool bit(L p,U i) const { return (b.at(p+i/8)>>(i%8))&1; }
    void mark(L p,U i,bool yes=true) {
        auto &v=b.at(p+i/8);
        if(yes) v|=1u<<(i%8); else v&=~(1u<<(i%8));
    }
    U bs() const { NEED(at(SB+24)<=6); return 1024u<<at(SB+24); }
    U width() const { return at(SB+76)?half(SB+88):128; }
    L pos(U block) const { return L(block)*bs(); }
    U groups() const { return up(at(SB+4)-at(SB+20),at(SB+32)); }
    L start(U group) const { return at(SB+20)+L(group)*at(SB+32); }
    bool backup(U g) const {
        if(!(at(SB+100)&1) || g<=1) return true;
        for(U base:{3,5,7}) for(L n=base;n<=g;n*=base) if(n==g) return true;
        return false;
    }
    L gd(U g=0) const {
        NEED(g<groups());
        U n=bs()/32, page=g/n;
        L block=at(SB+20)+1+page;
        if((at(SB+96)&16) && page>=at(SB+260)) block=start(page*n)+backup(page*n);
        return block*bs()+32*(g%n);
    }
    L inode(U ino) const {
        NEED(ino && ino<=at(SB));
        U count=at(SB+40);
        return pos(at(gd((ino-1)/count)+8))+(ino-1)%count*width();
    }
    L nth(U ino,L n) const {
        L p=inode(ino)+40, fan=bs()/4;
        if(n<12) return at(p+n*4);
        n-=12;
        L span=fan;
        for(U level=1;level<=3;level++,span*=fan) {
            if(n>=span){n-=span; continue;}
            U block=at(p+(11+level)*4);
            while(span>1 && block) {
                NEED(block<at(SB+4));
                span/=fan;
                block=at(pos(block)+4*(n/span));
                n%=span;
            }
            return block;
        }
        fail("logical address beyond triple indirection");
    }
    L entry(U dir,const string &name) const {
        for(U i=0;i<at(inode(dir)+4)/bs();i++) {
            L base=pos(nth(dir,i));
            for(U p=0;p<bs();) {
                L r=base+p;
                U len=half(r+4),n=at(r+6,(at(SB+96)&2)?1:2);
                if(bs()==65536 && len==65535) len=65536;
                NEED(len>=12 && !(len%4) && len<=bs()-p && n<=255 && n+8<=len);
                if(at(r) && n==name.size() && !std::memcmp(&b.at(r+8),name.data(),n)) return r;
                p+=len;
            }
        }
        return 0;
    }
    U find(const string &name,U dir=2) const {
        L p=entry(dir,name); NEED(p); return at(p);
    }
    void counts() const {
        NEED(half(SB+56)==0xef53 && at(SB+20)==U(bs()==1024));
        NEED(pos(at(SB+4))<=b.size() && at(SB)==groups()*at(SB+40));
        L blocks=0,inos=0;
        for(U g=0;g<groups();++g) {
            L d=gd(g),map=pos(at(d)),im=pos(at(d+4));
            U span=std::min<L>(at(SB+32),at(SB+4)-start(g)),fb=0,fi=0;
            for(U i=0;i<bs()*8;i++) {
                if(!bit(map,i)) {NEED(i<span);fb++;}
                if(!bit(im,i)) {NEED(i<at(SB+40));fi++;}
            }
            for(U off:{0,4,8}) {
                NEED(at(d+off)>=start(g) && at(d+off)<start(g)+span);
                NEED(bit(map,at(d+off)-start(g)));
            }
            for(U i=0;i<up(L(at(SB+40))*width(),bs());i++)
                NEED(bit(map,at(d+8)-start(g)+i));
            NEED(fb==half(d+12) && fi==half(d+14));
            blocks+=fb; inos+=fi;
        }
        NEED(blocks==at(SB+12) && inos==at(SB+16));
    }
};

// See Handbook, "A volume in 22 blocks". The constructor does not call
// mkfs, load a shared object or copy output from the system under test.
inline Image specimen(U revision=0,U log=0) {
    NEED(revision<=1 && log<=2);
    U size=1024u<<log, f=(log==0), count=8192;
    Image v(L(size)*count);
    U table=f+4,root=table+128*128/size, data=root+1;
    v.put(SB,128);v.put(SB+4,count);v.put(SB+12,count-data-1);v.put(SB+16,117);
    v.put(SB+20,f);v.put(SB+24,log);v.put(SB+28,log);
    v.put(SB+32,8192);v.put(SB+36,8192);v.put(SB+40,128);
    v.h(SB+54,20);v.h(SB+56,0xef53);v.h(SB+58,1);v.h(SB+60,2);
    v.put(SB+64,1600000000);v.put(SB+76,revision);
    if(revision) {
        v.put(SB+84,11);v.h(SB+88,128);v.put(SB+96,2);v.put(SB+100,3);
        v.text(SB+104,"0123456789abcdef");v.text(SB+120,"SPECIMEN");
    }
    L d=(f+1)*size,m=(f+2)*size,i=(f+3)*size;
    v.put(d,f+2);v.put(d+4,f+3);v.put(d+8,table);
    v.h(d+12,count-data-1);v.h(d+14,117);v.h(d+16,1);
    for(U k=0;k<size*8;k++) {
        v.mark(m,k,k<=data-f || k>=count-f);
        v.mark(i,k,k<11 || k>=128);
    }
    for(U n:{2,11}) {
        L p=table*size+(n-1)*128;
        v.h(p,n==2?040755:0100644);v.put(p+4,n==2?size:6);
        for(U off:{8,12,16}) v.put(p+off,1600000000);
        v.h(p+26,n==2?2:1);v.put(p+28,size/512);v.put(p+40,n==2?root:data);
    }
    auto record=[&](U off,U ino,U rec,const string &name) {
        L r=root*size+off;
        v.put(r,ino);v.h(r+4,rec);v.put(r+6,name.size(),1);
        if(revision) v.put(r+7,ino==2?2:1,1);
        v.text(r+8,name);
    };
    record(0,2,12,".");record(12,2,12,"..");record(24,11,size-24,"hello");
    v.text(data*size,"ext2!\n");
    return v;
}
