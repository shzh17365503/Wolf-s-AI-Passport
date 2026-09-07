// main/badge_web_html.h —— 嵌入式工牌配置页(深色,移动端自适应)
// 由 badge_web.c 的 badgeweb_root GET "/" 直接原样返回。
#pragma once

#define BADGE_WEB_HTML \
    "<!DOCTYPE html><html lang=zh><head><meta charset=utf-8>" \
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">" \
    "<title>工牌配置</title><style>" \
    "body{background:#0a0e1a;color:#fff;font-family:-apple-system,Helvetica,Arial,sans-serif;margin:0 auto;padding:16px 14px 40px;max-width:420px}" \
    ".preview{background:#111a2e;border:1px solid #223;border-radius:16px;padding:18px 14px;text-align:center;margin-bottom:18px}" \
    ".preview .ph2{margin:0 0 12px;font-size:15px;color:#8ab}" \
    ".avatar{width:96px;height:96px;border-radius:18px;background:#1d2a4a;margin:0 auto 12px;display:flex;align-items:center;justify-content:center;font-size:40px;font-weight:800;color:#4ecdc4;overflow:hidden}" \
    ".avatar img{width:100%;height:100%;object-fit:cover}" \
    ".pn{font-size:24px;font-weight:800;margin:4px 0 2px}" \
    ".pc,.pt{font-size:13px;color:#8fb8c9;margin:2px 0}" \
    ".phint{font-size:11px;color:#5a6a7a;margin-top:10px}" \
    ".card{background:#101830;border:1px solid #1c2740;border-radius:12px;padding:14px;margin-bottom:14px}" \
    ".card h3{margin:0 0 6px;font-size:14px;color:#8ab}" \
    "label{display:block;font-size:12px;color:#9ab;margin:10px 0 5px}" \
    "input,select{width:100%;box-sizing:border-box;background:#0a0e1a;border:1px solid #2a3a55;border-radius:8px;color:#fff;padding:10px;font-size:14px}" \
    "input:focus,select:focus{outline:none;border-color:#4ecdc4}" \
    ".photoBox{display:flex;align-items:center;gap:10px;margin-top:10px}" \
    ".photoBox .thumb{width:52px;height:52px;border-radius:10px;background:#1d2a4a;overflow:hidden;flex:none;display:flex;align-items:center;justify-content:center}" \
    ".photoBox .thumb img{width:100%;height:100%;object-fit:cover}" \
    ".upbtn{flex:1;padding:11px;border:1px solid #2a3a55;border-radius:8px;background:#0a0e1a;color:#4ecdc4;font-size:14px}" \
    ".btn{display:block;width:100%;box-sizing:border-box;padding:14px;border:none;border-radius:10px;font-size:16px;font-weight:700;cursor:pointer;color:#02131a;background:linear-gradient(90deg,#16a085,#1abc9c)}" \
    ".btn:active{opacity:.85}" \
    ".tabs{display:flex;gap:8px;margin-bottom:14px}" \
    ".tabs div{flex:1;text-align:center;padding:9px;border-radius:10px;background:#101830;border:1px solid #1c2740;font-size:14px;color:#9ab;cursor:pointer}" \
    ".tabs div.on{background:#4ecdc4;color:#062a;border-color:#4ecdc4;font-weight:700}" \
    ".toast{position:fixed;left:50%;bottom:24px;transform:translateX(-50%);background:#4ecdc4;color:#062a;padding:10px 18px;border-radius:8px;font-size:13px;font-weight:600;display:none;z-index:9}" \
    "</style></head><body>" \
    "<div class=preview><div class=ph2>工牌预览</div>" \
    "<div class=avatar id=prevImg></div>" \
    "<div class=pn id=prevName>未设置</div>" \
    "<div class=pc id=prevCompany></div><div class=pt id=prevTitle></div>" \
    "<div class=phint>按确定键查看个人二维码</div></div>" \
    "<div class=tabs id=tabs></div>" \
    "<div id=cards></div>" \
    "<div class=toast id=toast></div>" \
    "<input type=file id=fileIn accept=\"image/*\" style=display:none>" \
    "<canvas id=photoCv width=120 height=120 style=display:none></canvas>" \
    "<script>" \
    "var DATA=[],CUR=0;" \
    "var STATUS=[[-1,'不显示'],[0,'在岗'],[1,'会议中'],[2,'忙碌'],[3,'外出'],[4,'休假']];" \
    "function $(id){return document.getElementById(id);}" \
    "function esc(s){var d=document.createElement('div');d.textContent=String(s==null?'':s);return d.innerHTML;}" \
    "function toast(m){var t=$('toast');t.textContent=m;t.style.display='block';clearTimeout(t.h);t.h=setTimeout(function(){t.style.display='none';},2200);}" \
    "function post(url,data,ct,cb){var x=new XMLHttpRequest();x.open('POST',url);if(ct)x.setRequestHeader('Content-Type',ct);x.onload=function(){cb&&cb(x);};x.send(data);}" \
    "function selHtml(v){var s='';for(var i=0;i<STATUS.length;i++){if(STATUS[i][0]===v)s+='<option value='+v+' selected>'+STATUS[i][1]+'</option>';else s+='<option value='+STATUS[i][0]+'>'+STATUS[i][1]+'</option>';}return s;}" \
    "function build(){var t=$('tabs');t.innerHTML='';for(var i=0;i<DATA.length;i++){(function(k){var d=document.createElement('div');d.textContent='工牌'+(k+1);if(k===CUR)d.className='on';else d.className='';d.onclick=function(){CUR=k;build();};t.appendChild(d);})(i);}" \
    "var b=DATA[CUR];$('cards').innerHTML=" \
    "'<div class=card><h3>基本资料</h3>'+" \
    "'<label>姓名(≤24字节)</label><input id=n maxlength=24 value=\"'+esc(b.name)+'\">'+" \
    "'<label>公司名称(≤24字节)</label><input id=co maxlength=24 value=\"'+esc(b.company)+'\">'+" \
    "'<label>职务(≤24字节)</label><input id=ti maxlength=24 value=\"'+esc(b.title)+'\">'+" \
    "'<label>即时状态</label><select id=st>'+selHtml(b.status)+'</select>'+" \
    "'<label>二维码内容(留空自动生成名片)</label><input id=qr maxlength=96 value=\"'+esc(b.qr)+'\" placeholder=\"http:// 或任意文本\">'+" \
    "'</div>'+" \
    "'<div class=card><h3>头像</h3><div class=photoBox><div class=thumb id=thumbI>'+phThumb()+'</div><button class=upbtn id=upb type=button>上传照片</button></div></div>'+" \
    "'<button class=btn onclick=save()>保存并同步到工牌</button>';" \
    "$('n').oninput=upd;$('co').oninput=upd;$('ti').oninput=upd;$('st').onchange=upd;$('qr').oninput=upd;" \
    "$('upb').onclick=function(){$('fileIn').click();};upd();" \
    "}" \
    "function phThumb(){return imgCache?'<img src=\"'+imgCache+'\">':'<span style=color:#5a6a7a;font-size:22px>+</span>';}" \
    "var imgCache='';" \
    "function upd(){var b=DATA[CUR];b.name=$('n').value;b.company=$('co').value;b.title=$('ti').value;b.status=parseInt($('st').value);b.qr=$('qr').value;updatePreview();}" \
    "function updatePreview(){" \
    "$('prevName').textContent=DATA[CUR].name||'未设置';" \
    "$('prevCompany').textContent=DATA[CUR].company;" \
    "$('prevTitle').textContent=DATA[CUR].title;" \
    "$('prevImg').innerHTML=imgCache?'<img src=\"'+imgCache+'\">':'<span>'+(esc(DATA[CUR].name||'?').charAt(0).toUpperCase())+'</span>';" \
    "}" \
    "function uploadPhoto(file){var u=URL.createObjectURL(file);var im=new Image();im.onload=function(){var cv=$('photoCv'),g=cv.getContext('2d');g.fillStyle='#1d2a4a';g.fillRect(0,0,120,120);var s=Math.max(120/im.width,120/im.height),ow=im.width*s,oh=im.height*s;g.drawImage(im,(120-ow)/2,(120-oh)/2,ow,oh);imgCache=cv.toDataURL('image/png');updatePreview();var d=g.getImageData(0,0,120,120).data,out=new Uint8Array(120*120*2),p=0;for(var i=0;i<d.length;i+=4){var rr=d[i]>>3,gg=d[i+1]>>2,bb=d[i+2]>>3,v=(rr<<11)|(gg<<5)|bb;out[p++]=v&255;out[p++]=v>>8;}post('/api/photo?i='+CUR,out,'application/octet-stream',function(x){toast(x.status===200?'照片已上传':'照片上传失败('+x.status+',请重试)');});};im.src=u;}" \
    "function save(){var b=DATA[CUR];var body=JSON.stringify({name:b.name,company:b.company,title:b.title,status:b.status,qr:b.qr});post('/api/save?i='+CUR,body,'application/json',function(){toast('已同步到工牌 '+(CUR+1));});}" \
    "function load(){var x=new XMLHttpRequest();x.open('GET','/api/list');x.onload=function(){if(x.status===200){DATA=JSON.parse(x.responseText).badges;build();}};x.send();}" \
    "window.onload=function(){$('fileIn').onchange=function(){if(this.files[0])uploadPhoto(this.files[0]);};load();};" \
    "</script></body></html>"