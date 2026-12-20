#pragma once
#include "paint.h"
#include <map>
#include <optional>
#include <vector>
#include <cwctype>

// Keep the HMENU, command IDs, submenus and Windows' modal menu loop.
// Style only the items for the duration of their popup.
namespace popup {
using namespace paint;
struct Row {
    std::wstring label;
    UINT type{};
    bool submenu{};
};
struct Style {
    std::vector<Row> rows;
    MENUINFO original{sizeof(MENUINFO)};
    HBRUSH background{};
    HFONT font{};
    float scale{1};
    bool checks{};
    int px(float value) const {return int(std::lround(value*scale));}
    ~Style(){
        if(font)DeleteObject(font);
        if(background)DeleteObject(background);
    }
};
inline thread_local std::map<HMENU,Style> active;

inline void begin(HMENU handle,float scale){
    HIGHCONTRASTW hc{sizeof(hc)};
    if(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0) && (hc.dwFlags&HCF_HIGHCONTRASTON))return;
    int count=GetMenuItemCount(handle);
    if(count<=0 || active.contains(handle))return;
    auto& style=active[handle];
    style.scale=scale;
    style.original.fMask=MIM_BACKGROUND|MIM_STYLE;
    if(!GetMenuInfo(handle,&style.original)){active.erase(handle);return;}
    style.rows.resize(count);
    for(int i=0;i<count;++i){
        MENUITEMINFOW info{sizeof(info)};
        info.fMask=MIIM_FTYPE|MIIM_STATE|MIIM_SUBMENU|MIIM_DATA|MIIM_STRING;
        if(!GetMenuItemInfoW(handle,i,TRUE,&info) || info.dwItemData ||
           (info.fType&(MFT_OWNERDRAW|MFT_BITMAP))){active.erase(handle);return;}
        auto& row=style.rows[i];
        row.type=info.fType;
        row.submenu=info.hSubMenu!=nullptr;
        style.checks|=(info.fState&MFS_CHECKED)!=0;
        if(info.cch){
            row.label.resize(++info.cch);
            info.dwTypeData=row.label.data();
            if(!GetMenuItemInfoW(handle,i,TRUE,&info)){active.erase(handle);return;}
            row.label.resize(info.cch);
        }
    }
    style.background=CreateSolidBrush(Gdiplus::Color(menu::background).ToCOLORREF());
    style.font=CreateFontW(-style.px(menu::fontSize),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,
                           DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
    MENUINFO options=style.original;
    options.hbrBack=style.background;
    options.dwStyle|=MNS_NOCHECK;
    if(!style.font || !style.background || !SetMenuInfo(handle,&options)){active.erase(handle);return;}
    for(int i=0;i<count;++i){
        MENUITEMINFOW info{sizeof(info)};
        info.fMask=MIIM_FTYPE|MIIM_DATA;
        info.fType=style.rows[i].type|MFT_OWNERDRAW;
        info.dwItemData=reinterpret_cast<ULONG_PTR>(&style.rows[i]);
        SetMenuItemInfoW(handle,i,TRUE,&info);
    }
}

inline void end(HMENU handle){
    auto it=active.find(handle);
    if(it==active.end())return;
    auto& style=it->second;
    for(UINT i=0;i<style.rows.size();++i){
        MENUITEMINFOW info{sizeof(info)};
        info.fMask=MIIM_FTYPE|MIIM_DATA;
        info.fType=style.rows[i].type;
        SetMenuItemInfoW(handle,i,TRUE,&info);
    }
    SetMenuInfo(handle,&style.original);
    active.erase(it);
}

inline void draw(const Style& style,const Row& row,const DRAWITEMSTRUCT& item){
    HDC dc=item.hDC;
    RECT r=item.rcItem;
    const bool disabled=(item.itemState&(ODS_DISABLED|ODS_GRAYED))!=0;
    Ink color=disabled?menu::disabled:menu::foreground;
    FillRect(dc,&r,style.background);
    {
        Gdiplus::Graphics g(dc);
        g.SetPageUnit(Gdiplus::UnitPixel);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.TranslateTransform(float(r.left),float(r.top));
        g.ScaleTransform(style.scale,style.scale);
        Canvas c{g};
        float width=(r.right-r.left)/style.scale, height=(r.bottom-r.top)/style.scale;
        float mid=height*.5f;
        if(row.type&MFT_SEPARATOR){
            c.stroke(9,mid,width-9,mid,menu::border);
            return;
        }
        if(!disabled && (item.itemState&ODS_SELECTED))
            c.box(4,1,width-8,height-2,menu::radius,menu::highlight);
        if(item.itemState&ODS_CHECKED){
            c.stroke(13,mid,16,mid+3,color,1.6f);
            c.stroke(16,mid+3,22,mid-4,color,1.6f);
        }
        if(row.submenu){
            c.stroke(width-19,mid-4,width-15,mid,color,1.3f);
            c.stroke(width-15,mid,width-19,mid+4,color,1.3f);
        }
    }
    r.left+=style.px(style.checks?32.f:15.f);
    r.right-=style.px(row.submenu?32.f:15.f);
    const int saved=SaveDC(dc);
    SelectObject(dc,style.font);
    SetBkMode(dc,TRANSPARENT);
    SetTextColor(dc,Gdiplus::Color(color).ToCOLORREF());
    UINT flags=DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS;
    if(item.itemState&ODS_NOACCEL)flags|=DT_HIDEPREFIX;
    DrawTextW(dc,row.label.c_str(),int(row.label.size()),&r,flags);
    RestoreDC(dc,saved);
    // User32 paints a second system arrow after drawing an owner-drawn submenu.
    if(row.submenu)ExcludeClipRect(dc,r.right,item.rcItem.top,item.rcItem.right,item.rcItem.bottom);
}

inline std::optional<LRESULT> handle(UINT msg,WPARAM wp,LPARAM lp,float scale){
    if(msg==WM_INITMENUPOPUP && !HIWORD(lp))begin(reinterpret_cast<HMENU>(wp),scale);
    if(msg==WM_UNINITMENUPOPUP)end(reinterpret_cast<HMENU>(wp));
    if(active.empty())return {};
    if(msg==WM_MEASUREITEM && !wp && lp){
        auto& item=*reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if(item.CtlType!=ODT_MENU)return {};
        for(auto& entry:active){
            auto& s=entry.second;
            for(auto& row:s.rows)if(item.itemData==reinterpret_cast<ULONG_PTR>(&row)){
                float width=text::measure(row.label,menu::fontSize)+(s.checks?49.f:32.f)+(row.submenu?18.f:0.f);
                item.itemWidth=s.px(std::clamp(width,175.f,420.f));
                item.itemHeight=s.px((row.type&MFT_SEPARATOR)?9.f:menu::rowHeight);
                return TRUE;
            }
        }
    }
    if(msg==WM_DRAWITEM && !wp && lp){
        auto& item=*reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        auto it=active.find(reinterpret_cast<HMENU>(item.hwndItem));
        if(item.CtlType==ODT_MENU && it!=active.end()){
            for(auto& row:it->second.rows)if(item.itemData==reinterpret_cast<ULONG_PTR>(&row)){
                draw(it->second,row,item);
                return TRUE;
            }
        }
    }
    if(msg==WM_MENUCHAR){
        auto it=active.find(reinterpret_cast<HMENU>(lp));
        if(it==active.end())return {};
        const auto& rows=it->second.rows;
        for(UINT i=0;i<rows.size();++i){
            const auto& label=rows[i].label;
            for(size_t j=0;j+1<label.size();++j)if(label[j]==L'&'){
                if(label[++j]==L'&')continue;
                if(std::towupper(label[j])==std::towupper(LOWORD(wp)) &&
                   !(GetMenuState(it->first,i,MF_BYPOSITION)&(MF_GRAYED|MF_DISABLED)))
                    return MAKELRESULT(i,MNC_EXECUTE);
            }
        }
    }
    return {};
}
}
