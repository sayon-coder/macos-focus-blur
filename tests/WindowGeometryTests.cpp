#include "WindowGeometry.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>
namespace {
using focusglass::geometry::Area;
using focusglass::geometry::Intersects;
using focusglass::geometry::Rect;
using focusglass::geometry::Subtract;
bool Require(bool condition,const char* message){
    if(condition)return true;
    std::cerr<<"FAILED: "<<message<<'\n';
    return false;
}
bool RegionsAreValidAndDisjoint(const std::vector<Rect>& regions){
    for(std::size_t i=0;i<regions.size();++i){
        if(!focusglass::geometry::IsValid(regions[i]))return false;
        for(std::size_t j=i+1;j<regions.size();++j)if(Intersects(regions[i],regions[j]))return false;
    }
    return true;
}
std::vector<Rect> SubtractMany(Rect source,const std::array<Rect,2>& occluders){
    std::vector<Rect> visible{source};
    for(const Rect& occluder:occluders){
        std::vector<Rect> remaining;
        for(const Rect& region:visible){
            const auto result=Subtract(region,occluder);
            for(std::size_t i=0;i<result.count;++i)remaining.push_back(result.regions[i]);
        }
        visible.swap(remaining);
    }
    return visible;
}
}
int main(){
    bool success=true;
    const auto center=Subtract({0,0,100,100},{25,25,75,75});
    std::uint64_t centerArea=0;
    std::vector<Rect> centerRegions;
    for(std::size_t i=0;i<center.count;++i){centerArea+=Area(center.regions[i]);centerRegions.push_back(center.regions[i]);}
    success&=Require(center.count==4,"center cutout must produce four visible pieces");
    success&=Require(centerArea==7500,"center cutout must preserve 75 percent of source area");
    success&=Require(RegionsAreValidAndDisjoint(centerRegions),"center cutout pieces must be valid and disjoint");
    const auto fullyCovered=Subtract({0,0,100,100},{-10,-10,110,110});
    success&=Require(fullyCovered.count==0,"complete occlusion must produce no visible region");
    const auto edgeTouch=Subtract({0,0,100,100},{100,0,150,100});
    success&=Require(edgeTouch.count==1,"touching edges must not count as overlap");
    success&=Require(edgeTouch.count==1&&Area(edgeTouch.regions[0])==10000,"edge touch must preserve full area");
    const auto halfCovered=Subtract({0,0,100,100},{50,-20,150,120});
    success&=Require(halfCovered.count==1&&Area(halfCovered.regions[0])==5000,"half cover must leave half the source");
    const auto multi=SubtractMany({0,0,100,100},{Rect{10,10,60,60},Rect{40,40,90,90}});
    std::uint64_t remaining=0;
    for(const Rect& region:multi)remaining+=Area(region);
    success&=Require(RegionsAreValidAndDisjoint(multi),"multiple occluders must leave disjoint regions");
    success&=Require(remaining==5400,"overlapping occluders must not double-subtract their shared area");
    if(!success)return 1;
    std::cout<<"All FocusGlass window-geometry tests passed.\n";
    return 0;
}
