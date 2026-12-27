#pragma once
#include "pather.h"

namespace studio::navigation::paths {
struct Point { double x,z; };
using Line=std::vector<Point>;
inline Line even(const Line& p,double gap) {
    if(p.empty())return {};
    std::vector<double> s{0.};Line q{p.front()};
    for(std::size_t i=1;i<p.size();++i) {
        const double l=std::hypot(p[i].x-q.back().x,p[i].z-q.back().z);
        if(l>1e-9){q.push_back(p[i]);s.push_back(s.back()+l);}
    }
    if(q.size()<2)return q;
    const int n=std::max(2,int(std::lround(s.back()/gap))+1);
    Line out(n);std::size_t k=0;
    for(int i=0;i<n;++i) {
        const double t=s.back()*i/(n-1);
        while(k+2<s.size()&&s[k+1]<t)++k;
        const double f=(t-s[k])/(s[k+1]-s[k]);
        out[i]={q[k].x+(q[k+1].x-q[k].x)*f,q[k].z+(q[k+1].z-q[k].z)*f};
    }
    return out;
}
// Room to spare around a walker: metres from each cell to the nearest one on the other side of "can stand here",
// positive where a walker can. Softened over two cells, so it has a slope to follow.
class Clearance {
    int width_{},height_{};double x0_{},z0_{},cell_{};
    std::vector<std::uint8_t> stand_;std::vector<float> spare_;
    // Squared distance to the nearest set cell, exactly: along each row, then each column (lower envelope of parabolas).
    std::vector<float> squared(std::uint8_t set) const {
        std::vector<float> d(stand_.size());
        for(std::size_t i=0;i<d.size();++i)d[i]=stand_[i]==set?0.f:1e12f;
        const int most=std::max(width_,height_);
        std::vector<double> f(most),z(most+1);std::vector<int> v(most);
        const auto pass=[&](float* at,int n,int step) {
            for(int i=0;i<n;++i)f[i]=at[std::ptrdiff_t(i)*step];
            int k=0;v[0]=0;z[0]=-1e30;z[1]=1e30;
            for(int q=1;q<n;++q) {
                double s;
                for(;;){s=((f[q]+double(q)*q)-(f[v[k]]+double(v[k])*v[k]))/(2.*q-2.*v[k]);if(s>z[k]||k==0)break;--k;}
                if(s<=z[k]){v[k]=q;z[k+1]=1e30;continue;}
                ++k;v[k]=q;z[k]=s;z[k+1]=1e30;
            }
            k=0;
            for(int q=0;q<n;++q){while(z[k+1]<q)++k;at[std::ptrdiff_t(q)*step]=float(std::min(1e12,double(q-v[k])*(q-v[k])+f[v[k]]));}
        };
        for(int j=0;j<height_;++j)pass(d.data()+std::size_t(j)*width_,width_,1);
        for(int i=0;i<width_;++i)pass(d.data()+i,height_,width_);
        return d;
    }
public:
    explicit Clearance(const RoomSearch& fine):width_(fine.width()),height_(fine.height()),x0_(fine.x0()),z0_(fine.z0()),cell_(fine.cell()) {
        for(const double y:fine.floors())stand_.push_back(std::isfinite(y));
        const auto in=squared(0),out=squared(1);
        std::vector<float> d(in.size());
        for(std::size_t i=0;i<d.size();++i)d[i]=std::clamp(float((std::sqrt(double(in[i]))-std::sqrt(double(out[i])))*cell_),-1.f,1.f);
        constexpr int reach=6;std::array<float,2*reach+1> k{};float sum=0.f;
        for(int i=-reach;i<=reach;++i)sum+=k[i+reach]=std::exp(-float(i*i)/8.f);
        const auto soft=[&](const std::vector<float>& a,int step,int n,int lines,int line) {
            std::vector<float> b(a.size());
            for(int j=0;j<lines;++j)for(int i=0;i<n;++i) {
                float v=0.f;
                for(int t=-reach;t<=reach;++t)v+=k[t+reach]*a[std::size_t(j)*line+std::size_t(std::clamp(i+t,0,n-1))*step];
                b[std::size_t(j)*line+std::size_t(i)*step]=v/sum;
            }
            return b;
        };
        spare_=soft(soft(d,1,width_,height_,width_),width_,height_,width_,1);
    }
    int width() const {return width_;}
    int height() const {return height_;}
    double x0() const {return x0_;}
    double z0() const {return z0_;}
    std::size_t at(const Point& p) const {
        return std::size_t(std::clamp(int(std::floor((p.z-z0_)/cell_)),0,height_-1))*width_+std::clamp(int(std::floor((p.x-x0_)/cell_)),0,width_-1);
    }
    bool stands(const Point& p) const {return stand_[at(p)]!=0;}
    int blocked(const Line& line) const {int n=0;for(const auto& p:even(line,.04))n+=!stand_[at(p)];return n;}
    double spare(std::size_t i) const {return spare_[i];}
    Point slope(std::size_t i) const {
        const int x=int(i%width_),z=int(i/width_);
        if(x<1||x>=width_-1||z<1||z>=height_-1)return {0.,0.};
        return {(spare_[i+1]-spare_[i-1])/(2.*cell_),(spare_[i+width_]-spare_[i-width_])/(2.*cell_)};
    }
};
// The least change of curvature between held ends, pushed off whatever is nearer than 15 cm beyond the body.
inline Line bend(const Clearance& c,Line q,int rounds) {
    std::vector<std::array<double,4>> stiff,L;
    for(int round=0;round<rounds;++round) {
        if(round%15==0) {
            q=even(q,.1);
            const int n=int(q.size());
            if(n<5)return q;
            stiff.assign(n,{});
            const auto add=[&](std::span<const double> k,double w) {
                for(int i=0;i+int(k.size())<=n;++i)for(std::size_t a=0;a<k.size();++a)for(std::size_t b=a;b<k.size();++b)stiff[i+b][b-a]+=w*k[a]*k[b];
            };
            constexpr std::array<double,3> curve{1.,-2.,1.};constexpr std::array<double,4> change{-1.,3.,-3.,1.};
            add(curve,40.);add(change,400.);
        }
        const int n=int(q.size());
        L=stiff;Line z=q;
        for(int i=0;i<n;++i) {
            const auto k=c.at(q[i]);
            double w=1.;
            if(i<2||i>=n-2)w=1e6;
            else if(const double need=std::clamp(.15-c.spare(k),0.,.12);need>0.) {
                const auto away=c.slope(k);
                w=31.;z[i].x+=need*away.x;z[i].z+=need*away.z;
            }
            L[i][0]+=w;z[i].x*=w;z[i].z*=w;
        }
        for(int i=0;i<n;++i) {              // Cholesky, three below the diagonal
            const int low=std::max(0,i-3);
            for(int j=low;j<=i;++j) {
                double v=L[i][i-j];
                for(int k=low;k<j;++k)if(j-k<=3)v-=L[i][i-k]*L[j][j-k];
                L[i][i-j]=i==j?std::sqrt(v):v/L[j][0];
            }
            for(int k=low;k<i;++k){z[i].x-=L[i][i-k]*z[k].x;z[i].z-=L[i][i-k]*z[k].z;}
            z[i].x/=L[i][0];z[i].z/=L[i][0];
        }
        for(int i=n-1;i>=0;--i) {
            for(int k=i+1;k<std::min(n,i+4);++k){z[i].x-=L[k][k-i]*z[k].x;z[i].z-=L[k][k-i]*z[k].z;}
            z[i].x/=L[i][0];z[i].z/=L[i][0];
        }
        q=std::move(z);
    }
    return q;
}
// The route as a person walks it: bent as far as it goes without touching more than the route itself did.
inline Line natural(const Clearance& c,const Line& route) {
    const int touched=c.blocked(route);
    for(const int rounds:{60,25,10,4}) {
        auto line=bend(c,route,rounds);
        if(c.blocked(line)<=touched)return line;
    }
    return even(route,.1);
}
}
