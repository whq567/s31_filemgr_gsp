// Run from the project root with Node 20+ and Edge, or set EDGE_PATH.
import fs from "node:fs";
import path from "node:path";
import assert from "node:assert/strict";
import {pathToFileURL} from "node:url";
import {spawn} from "node:child_process";
import {setTimeout as delay} from "node:timers/promises";

async function exercise() {
  let checks=0;
  function check(value, description) {
    if (!value) throw new Error(description);
    checks++;
  }
  const $ = id=>document.getElementById(id);
  const click = selector=>{
    const target=document.querySelector(selector);
    check(target,"missing "+selector);
    target.click();
  };
  const tab=pg=>click('[data-page="'+pg+'"]');
  const layer=id=>click('#layerList [data-id="'+id+'"]');
  function change(id,value,type="change") {
    $(id).value=value;
    $(id).dispatchEvent(new Event(type,{bubbles:true}));
  }
  const api=window.v6Test;
  const defaults=await api.generateExportJson();
  const base=JSON.parse(defaults);
  const presetButtons=[...document.querySelectorAll("[data-preset]")].map(button=>button.dataset.preset);
  check(presetButtons.length===8,"eight presets");
  check(document.querySelector("[data-preset].active")?.dataset.preset==="classic","default preset");
  let presetFixture;
  for (const id of presetButtons) {
    if (id==="classic") continue;
    click('[data-preset="'+id+'"]');
    const json=await api.generateExportJson();
    const colored=JSON.parse(json);
    if (id==="aurora") presetFixture=colored;
    check(colored.version===7 && Object.keys(colored.pages).length===13,id+" export");
    check(colored.pages.music.elements.background.fill.image.startsWith("data:image/jpeg"),id+" background");
    check(colored.pages.music.elements.background.fill.image!==base.pages.music.elements.background.fill.image,id+" unique style");
    for (const [page,d] of Object.entries(base.pages)) {
      for (const [key,element] of Object.entries(d.elements)) {
        const applied=colored.pages[page].elements[key];
        check(["x","y","w","h","z","page"].every(k=>applied[k]===element[k]),id+" "+page+"."+key+" position");
        check(JSON.stringify(applied.action)===JSON.stringify(element.action),id+" "+page+"."+key+" action");
      }
    }
    click("#presetUndo");
    check(await api.generateExportJson()===defaults,id+" undo");
  }
  for(const pg of ["apps","shelf","readerMenu","gallery","viewer","transfer"]) {
    check(base.pages[pg].elements,"application page "+pg);
  }
  click("#openReaderStyle");
  check($("readerStyle").open && !$("saveBookStyle").disabled,"reader dialog");
  change("bookFg","#0d1117","input");
  check($("saveBookStyle").disabled,"reader contrast");
  change("bookFg","#e6edf3","input");
  const saveURL=URL.createObjectURL,saveClick=HTMLAnchorElement.prototype.click;
  let cfg;
  URL.createObjectURL=b=>{cfg=b;return "blob:test"};
  HTMLAnchorElement.prototype.click=()=>{};
  click("#saveBookStyle");
  URL.createObjectURL=saveURL;HTMLAnchorElement.prototype.click=saveClick;
  const cfgText=await cfg.text();
  check(cfgText.includes("crc=BE1147AE") && cfgText.endsWith("status=0\n"),"reader file");
  const dtBook=new DataTransfer();
  dtBook.items.add(new File([cfg],"books_reader.cfg"));
  change("bookMargin",39,"input");
  $("bookFile").files=dtBook.files;
  await $("bookFile").onchange({target:$("bookFile")});
  check($("bookMargin").value==="20","reader import");
  click("#closeBookStyle");
  const original=structuredClone(base);
  for(const k of ["apps","shelf","readerMenu","gallery","viewer","transfer"]) delete original.pages[k];
  check(api.sanitizeImportedTheme(original).state.readerMenu.elements.fontValue.h===59,"legacy app defaults");
  check(base.version===7,"schema");
  check(Object.keys(base.pages).length===13,"tabs");
  check(base.pages.home.pageCount===1 && Object.keys(base.pages.home.elements).length===5 && base.pages.home.elements.home_tile_5.action.id==="books","home");
  for(const [pg,page] of Object.entries(base.pages)) {
    tab(pg);
    for(const [id,el] of Object.entries(page.elements)) {
      layer(id);
      if(el.kind==="tap") continue;
      check($("brightness")?.value===String(el.brightness ?? 100),pg+"."+id+" brightness");
      change("brightness",67,"input");
      const node=document.querySelector('#stage [data-id="'+id+'"]');
      check(node?.style.filter.includes("brightness(67%)"),pg+"."+id+" dimmed");
      change("brightnessNum",142);
      check(node.style.filter.includes("invert"),pg+"."+id+" lighten");
    }
    if (["quick","settings","musicMenu","videoMenu"].includes(pg)) {
      layer("close");
      const target=document.querySelector('#stage [data-id="close"]');
      const box=target.getBoundingClientRect();
      const start={clientX:box.left+10,clientY:box.top+10,bubbles:true};
      target.dispatchEvent(new PointerEvent("pointerdown",start));
      window.dispatchEvent(new PointerEvent("pointermove",{...start,clientX:start.clientX-25}));
      window.dispatchEvent(new PointerEvent("pointerup"));
      check(+$("in_x").value===+base.pages[pg].elements.close.x-19,pg+" drag");
      change("caption","收起菜单");
      change("in_x",325);
      change("in_radius",8);
      change("fill_color","#7196ab","input");
      change("in_text_color","#eeeeee","input");
      change("in_opacity",78,"input");
      check($("mediaPanels").style.display==="none","media panel hidden");
    }
    if(pg==="music" || pg==="video") {
      click("#addLayerBtn");
      change("brightness",120,"input");
    }
  }
  tab("quick");
  for (const [id,title] of [["wifiPower","无线"],["btPower","耳机"]]) {
    layer(id);
    change("caption",title);
    change("activeColor","#128c71","input");
    const text=document.querySelector('#stage [data-id="'+id+'"] .lab').textContent;
    check(text===title+(id==="btPower"?" 开":" 关"),id+" state preview");
  }
  tab("videoMenu");
  layer("res2");
  change("activeColor","#d05070","input");
  tab("home");
  layer("home_tile_1");
  const canvas=document.createElement("canvas");
  canvas.width=80; canvas.height=40;
  const ctx=canvas.getContext("2d");
  ctx.fillStyle="#23ab8e";ctx.fillRect(10,10,60,20);
  const blob=await new Promise(resolve=>canvas.toBlob(resolve));
  const dt=new DataTransfer();
  dt.items.add(new File([blob],"icon.png",{type:"image/png"}));
  $("tileFile").files=dt.files;
  await $("tileFile").onchange({target:$("tileFile")});
  check(!!$("tileFit"),"image upload");
  change("tileFit","contain");
  click("#hideTitle");
  change("fill_type","gradient");
  change("fill_c1","#223344","input");
  change("fill_angle",90);
  tab("quick");
  layer("wifiPower");
  change("fill_type","gradient");
  change("fill_c1","#445566","input");
  change("fill_angle",90);
  check(document.querySelector('#stage [data-id="wifiPower"]').style.backgroundImage.includes("linear-gradient"),"gradient preview");
  layer("btPower");
  $("tileFile").files=dt.files;
  await $("tileFile").onchange({target:$("tileFile")});
  check($("hideTitle").disabled,"wireless status stays visible");
  change("fill_type","image");
  $("fill_file").files=dt.files;
  $("fill_file").dispatchEvent(new Event("change"));
  for (let i=0;i<25 && $("fill_clear") && !$("props").textContent.includes("已设置图片");i++)
    await new Promise(resolve=>setTimeout(resolve,30));
  const edited=JSON.parse(await api.generateExportJson());
  const tile=edited.pages.home.elements.home_tile_1;
  check(tile.art.startsWith("data:image/png;base64,") && tile.hideTitle && tile.artFit==="contain","tile options");
  check(tile.action.id==="filemgr","unchanged action");
  const image=new Image();
  image.src=tile.art;
  await image.decode();
  check(image.width===tile.w && image.height===tile.h,"tile raster dimensions");
  const roundtrip=api.sanitizeImportedTheme(edited).state;
  for(const [pg,p] of Object.entries(roundtrip)) {
    for (const [id,e] of Object.entries(p.elements)) {
      check(e.brightness===(e.kind==="tap"?100:e.kind==="custom"?120:142),pg+"."+id+" roundtrip");
    }
    if(["quick","settings","musicMenu","videoMenu"].includes(pg)) {
      const b=p.elements.close;
      check(b.caption==="收起菜单" && b.x===325 && b.radius===8 && b.textColor==="#eeeeee" && b.fill.color==="#7196ab" && b.opacity===78,pg+" button "+JSON.stringify(b));
    }
  }
  for (const id of ["wifiPower","btPower"]) {
    const item=roundtrip.quick.elements[id];
    check(item.activeColor==="#128c71" && item.caption===(id==="wifiPower"?"无线":"耳机"),id+" persisted");
  }
  check(roundtrip.videoMenu.elements.res2.activeColor==="#d05070","active color");
  check(roundtrip.home.elements.home_tile_1.art===tile.art,"art persisted");
  check(roundtrip.quick.elements.wifiPower.fill.type==="gradient","menu gradient persisted");
  const radio=roundtrip.quick.elements.btPower;
  check(radio.art?.startsWith("data:image/png") && radio.fill.image?.startsWith("data:image/png"),"menu artwork and image fill persisted");
  tab("home");
  layer("home_tile_1");
  click("#tileClear");
  check(!$("tileFit"),"remove");
  for(const version of [3,4,5]) {
    const legacy=api.sanitizeImportedTheme({version,pages:{music:{elements:{}},video:{elements:{title:{x:19}}}}}).state;
    check(legacy.video.elements.title.x===(version===5?19:54),"legacy video");
    check(legacy.settings.elements.wifi && legacy.home.pageCount===1 && legacy.music.elements.cover.brightness===100,"legacy defaults");
  }
  const old=structuredClone(base);
  old.version=5;
  old.pages.home.pageCount=2;
  ["wifi","bluetooth","rescan","about"].forEach((id,i)=>{
    const t=structuredClone(old.pages.home.elements["home_tile_"+(i+1)]);
    t.y=i<2?60:236;t.h=160;t.page=1;t.action.id=id;t.title=["无线网络","蓝牙","重新扫描","关于"][i];t.z=50+i*10;
    t.fill.color=["#1f6feb","#bf8700","#1f883d","#6e7681"][i];
    old.pages.home.elements["home_tile_"+(i+5)]=t;
  });
  check(api.sanitizeImportedTheme(old).state.home.pageCount===1,"legacy settings page moved");
  old.pages.home.elements.home_tile_6.title="自定义";
  check(api.sanitizeImportedTheme(old).state.home.pageCount===2,"custom page kept");
  click("#resetAll");
  tab("settings");layer("wifi");
  check((await api.generateExportJson())===defaults,"restore");

  function petField(key,value) {
    const field=document.querySelector('#petForm [data-key="'+key+'"]');
    if (value===undefined) return field.type==="checkbox" ? field.checked : field.value;
    if (field.type==="checkbox") field.checked=value;
    else field.value=value;
    field.dispatchEvent(new Event("input",{bubbles:true}));
  }
  function petButton(container,label) {
    [...$(container).querySelectorAll("button")].find(b=>b.textContent.startsWith(label)).click();
  }
  function runPetFileOperation(run) {
    return new Promise((resolve,reject)=>{
      const form=$("petForm");
      const observer=new MutationObserver(()=>{
        if (form.hasAttribute("aria-busy")) return;
        observer.disconnect();
        resolve();
      });
      observer.observe(form,{attributes:true,attributeFilter:["aria-busy"]});
      run();
      if (!form.hasAttribute("aria-busy")) {
        observer.disconnect();
        reject(new Error("pet file operation did not start: "+$("petStatus").textContent));
      }
    });
  }
  async function petUpload(input,file) {
    const transfer=new DataTransfer();
    transfer.items.add(file);
    input.files=transfer.files;
    await runPetFileOperation(()=>input.dispatchEvent(new Event("change")));
  }
  function blobBase64(blob) {
    return new Promise((resolve,reject)=>{
      const reader=new FileReader();
      reader.onload=()=>resolve(reader.result.split(",")[1]);
      reader.onerror=()=>reject(reader.error);
      reader.readAsDataURL(blob);
    });
  }
  const blobs=new Map(), downloads=new Map();
  const objectURL=URL.createObjectURL, linkClick=HTMLAnchorElement.prototype.click;
  URL.createObjectURL=blob=>{
    const url=objectURL.call(URL,blob);
    if (blob.type!=="image/png") blobs.set(url,blob);
    return url;
  };
  HTMLAnchorElement.prototype.click=function() { downloads.set(this.download,blobs.get(this.href)); };

  const petValues=()=>[...$("petStats").querySelectorAll("progress")].map(p=>p.value).join(",");
  document.body.dataset.testStage="starter pet";
  click("#openPet");
  check($("layoutWorkspace").hidden && !$("petWorkspace").hidden,"pet workspace navigation");
  check(petValues()==="65,70,75,0","pet initial state");
  const starterImage=$("petPreviewImage");
  check(petField("name")==="小栀" && !$("petPoseLine").hidden && !starterImage.hidden,"starter visible without import");
  const screen=$("petStage");
  check(Math.abs(screen.clientWidth-screen.clientHeight)<=1 && starterImage.style.width==="100%","square display and default fullscreen fit");
  click("#petFullPreview");
  check($("petScreenHeader").hidden && $("petScreenDock").hidden && !$("petRevealPreview").hidden && !starterImage.hidden,
    "immersive preview hides panels only");
  click("#petRevealPreview");
  check(!$("petScreenDock").hidden && $("petRevealPreview").hidden,"tap restores controls");
  const starterSources=new Set();
  for(const [pose,label] of Object.entries({idle:"待机",happy:"开心",sleep:"睡眠",hungry:"饥饿",tired:"疲倦"})) {
    petButton("petPoseTabs",label);
    await starterImage.decode();
    check(starterImage.naturalWidth===170 && starterImage.naturalHeight===170,"starter dimensions "+pose);
    check($("petPreviewSource").textContent.includes("xiaozhi-"+pose+".png"),"starter direct portrait "+pose);
    check(!$("petPoseLine").hidden && $("petPoseLine").textContent===petField("pose_lines."+pose),"starter pose line "+pose);
    starterSources.add(starterImage.src);
  }
  check(starterSources.size===5,"five separate built-in portraits");
  for(const [action,label,pose] of [["feed","喂食","happy"],["rest","休息","sleep"],["pat","摸摸头","happy"]]) {
    petButton("petActions",label);
    check($("petDialogue").textContent===petField("actions."+action+".reply"),"starter action reply "+action);
    check($("petPreviewSource").textContent.includes("xiaozhi-"+pose+".png"),"starter action portrait "+action);
  }
  await runPetFileOperation(()=>click("#petPack"));
  check(downloads.has("xiaozhi-pet.zip") && $("petStatus").dataset.error==="false","starter ZIP download");
  const starterZip=await blobBase64(downloads.get("xiaozhi-pet.zip"));

  document.body.dataset.testStage="pet import";
  await petUpload($("petJsonFile"),new File(['{"version":1,"id":"momo","name":"桃桃","portrait":{"idle":"idle.png","happy":"idle.png"},"pose_lines":{"hungry":"饿啦"},"actions":{"feed":{"reply":"好吃！","close_reply":"你最懂我"}}}'],"pet.json"));
  check(petField("name")==="桃桃" && petField("care.decay_minutes")==="15","legacy pet card and default fields");
  check(petField("ui.zoom")==="100" && screen.dataset.dock==="bottom" && petField("ui.show_stats"),"legacy card gets UI defaults");
  document.body.dataset.testStage="invalid pet import";
  await petUpload($("petJsonFile"),new File(['{"version":2,"id":"bad"}'],"pet.json"));
  check(petField("id")==="momo" && $("petStatus").dataset.error==="true","invalid pet card leaves active card intact");
  petButton("petPoseTabs","饥饿");
  check($("petPoseLine").textContent==="饿啦" && !$("petPoseLine").hidden,"state dialogue preview");
  petButton("petActions","喂食");
  check(petValues()==="83,70,78,2" && $("petDialogue").textContent==="好吃！","feeding and custom dialogue");
  petButton("petActions","喂食");
  check(petValues()==="83,70,78,2" && $("petDialogue").textContent.includes("60 秒"),"feeding cooldown");
  petButton("petActions","休息");
  check(petValues()==="83,92,80,4" && $("petPreviewFace").dataset.pose==="sleep","rest pose");
  petButton("petActions","摸摸头");
  check(petValues()==="83,92,92,5" && $("petPreviewFace").dataset.pose==="happy","pat pose");
  click("#petAdvanceShort");
  check($("petPreviewFace").dataset.pose==="happy","pose still visible before timeout");
  click("#petAdvanceShort");
  check($("petPreviewFace").dataset.pose==="idle","pose returns to idle after timeout");
  click("#petAdvanceDecay");
  check(petValues()==="80,90,91,5","one decay interval");
  for(let i=0;i<26;i++) {
    petButton("petActions","喂食");
    click("#petAdvance");
  }
  check($("petPreviewName").textContent.includes("亲密") && $("petDialogue").textContent==="你最懂我","close stage dialogue");
  click("#petReset");
  check(petValues()==="65,70,75,0" && petField("name")==="桃桃","reset preserves card");

  document.body.dataset.testStage="pet artwork";
  const portraitCanvas=document.createElement("canvas");
  portraitCanvas.width=440;
  portraitCanvas.height=330;
  const portraitContext=portraitCanvas.getContext("2d");
  portraitContext.fillStyle="#ac5184";
  portraitContext.fillRect(20,20,400,290);
  const art=await new Promise(resolve=>portraitCanvas.toBlob(resolve,"image/png"));
  await petUpload($("petAssetFiles"),new File([art],"idle.png",{type:"image/png"}));
  petButton("petPoseTabs","睡眠");
  check(!$("petPreviewImage").hidden && $("petPreviewSource").textContent.includes("回退至待机"),"idle art fallback");
  const happyUpload=document.querySelectorAll('#petPortraitFields input[type=file]')[1];
  await petUpload(happyUpload,new File([art],"happy.png",{type:"image/png"}));
  check(petField("portrait.idle")==="idle.png" && petField("portrait.happy")==="momo-happy.png","replace image with shared filename");
  await $("petPreviewImage").decode();
  check($("petPreviewImage").naturalWidth===220 && $("petPreviewImage").naturalHeight===165,"resize portrait for device");
  const animated=Uint8Array.from(atob("R0lGODlhEAAMAIEAAAAAAN97ZQAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQJCgAAACwAAAAAEAAMAAAIJgABCBxIsKDBgwgTGgzAMIBCgQ0dPoz4EADFiQ0rXqzIsaNHAAEBACH5BAkUAAAALAcAAwAEAAYAgQAAAN97ZQAAAAAAAAgLAAMIHEiwoMGBAQEAIfkECQoAAAAsCwADAAQABgCBAAAA33tlAAAAAAAACAsAAwgcSLCgwYEBAQA7"),c=>c.charCodeAt(0));
  const sleepUpload=document.querySelectorAll('#petPortraitFields input[type=file]')[2];
  await petUpload(sleepUpload,new File([animated],"sample.gif",{type:"image/gif"}));
  check(petField("portrait.sleep")==="momo-sleep.gif","store GIF portrait reference");
  petButton("petActions","休息");
  await $("petPreviewImage").decode();
  check($("petPreviewImage").naturalWidth===16 && $("petPreviewSource").textContent.includes("momo-sleep.gif"),
    "preview GIF in simulated sleeping state");
  const badSize=animated.slice();
  badSize[7]=1;
  await petUpload(sleepUpload,new File([badSize],"oversized.gif",{type:"image/gif"}));
  check($("petStatus").dataset.error==="true" && petField("portrait.sleep")==="momo-sleep.gif","reject oversized GIF without losing portrait");

  document.body.dataset.testStage="pet exports";
  petField("ui.background","#39506a");
  petField("ui.panel","#183040");
  petField("ui.panel_opacity",60);
  petField("ui.dock","top");
  petField("ui.fit","cover");
  petField("ui.zoom",110);
  petField("ui.offset_x",46);
  petField("ui.show_stats",false);
  petField("ui.show_radios",false);
  petField("ui.show_pose_line",false);
  check(screen.dataset.dock==="top" && screen.style.getPropertyValue("--pet-bg")==="#39506a" &&
    screen.style.getPropertyValue("--pet-panel")==="#18304099","preview docking and colors");
  check(screen.style.getPropertyValue("--pet-x")==="60%" && parseFloat(starterImage.style.width)>110 &&
    $("petScreenStats").hidden && $("petScreenRadios").hidden && $("petPoseLine").hidden,"preview artwork positioning and optional info");
  petField("ui.start_fullscreen",true);
  check($("petScreenDock").hidden && !$("petRevealPreview").hidden,"start fullscreen preview");
  petField("name","超".repeat(14));
  click("#petExport");
  check(!$("petStatus").textContent.includes("已生成") && $("petStatus").textContent.includes("39"),"reject UTF-8 byte overflow");
  petField("name","新桃桃");
  click("#petExport");
  const exported=JSON.parse(await downloads.get("pet.json").text());
  check(exported.name==="新桃桃" && exported.pose_lines.hungry==="饿啦" && exported.portrait.happy==="momo-happy.png","device JSON export round trip");
  check(exported.ui.dock==="top" && exported.ui.fit==="cover" && exported.ui.zoom===110 &&
    exported.ui.offset_x===46 && exported.ui.start_fullscreen && !exported.ui.show_stats,"UI JSON export");
  await runPetFileOperation(()=>click("#petPack"));
  check(downloads.has("momo-pet.zip"),"zip generated: "+$("petStatus").textContent);
  const petZip=await blobBase64(downloads.get("momo-pet.zip"));
  document.body.dataset.testStage="toolbox";
  click("#openDevices");
  check(!$("deviceTools").hidden && $("petWorkspace").hidden,"device tools navigation");
  check(document.querySelector('[data-local="flash"]').disabled,"offline host commands disabled");
  click("#kitPictures");
  const imageFiles=new DataTransfer();
  for(let i=0;i<2;i++) imageFiles.items.add(new File([art],"试图.png",{type:"image/png"}));
  $("kitFiles").files=imageFiles.files;
  $("kitFiles").dispatchEvent(new Event("change"));
  const readyImage=async()=>{
    for(let i=0;i<70 && $("kitSave").disabled;i++)await new Promise(r=>setTimeout(r,25));
    check(!$("kitSave").disabled,"conversion ready: "+$("kitStatus").textContent);
  };
  await readyImage();
  click("#kitSave");
  const jpeg=await createImageBitmap(downloads.get("试图_920x920.jpg"));
  check(jpeg.width===920 && jpeg.height===920,"album preset");
  jpeg.close();
  await $("kitZip").onclick();
  const zipText=await downloads.get("S31-images.zip").text();
  check(zipText.includes("Pictures/试图_920x920_2.jpg"),"batch duplicate name handling");
  $("kitPreset").value="portrait";$("kitPreset").onchange();
  await readyImage();
  check($("kitCanvas").width===220 && $("kitCanvas").height===170,"portrait preset");
  await $("kitUse").onclick();
  check(!$("petWorkspace").hidden && $("toolWorkspace").hidden,"transfer to pet");
  URL.createObjectURL=objectURL;
  HTMLAnchorElement.prototype.click=linkClick;
  await petUpload($("petJsonFile"),new File([downloads.get("pet.json")],"pet.json"));
  check(petField("name")==="新桃桃" && petField("pose_lines.hungry")==="饿啦","reimport exported card");
  check(petField("ui.dock")==="top" && petField("ui.background")==="#39506a" && $("petScreenDock").hidden,
    "reimport restores custom UI and fullscreen startup");
  click("#petLoadStarter");
  check(petField("id")==="xiaozhi" && petValues()==="65,70,75,0","reload starter card after custom card");
  check(!$("petPreviewImage").hidden && !$("petPoseLine").hidden,"reload restores default images and text");
  click("#openLayout");
  check($("petWorkspace").hidden && (await api.generateExportJson())===defaults,"switch back preserves layout");
  check(!window.testErrors.length,window.testErrors.join(","));
  return {checks,defaults,edited,presetFixture,petZip,starterZip,animated: btoa(String.fromCharCode(...animated))};
}

function readStoredZip(zip) {
  const entries=new Map();
  for(let i=0;zip.readUInt32LE(i)===0x04034b50;) {
    const size=zip.readUInt32LE(i+18);
    const length=zip.readUInt16LE(i+26);
    const start=i+30+length;
    const name=zip.toString("utf8",i+30,start);
    entries.set(name,zip.subarray(start,start+size));
    i=start+size;
  }
  return entries;
}

const build=path.resolve("build");
fs.mkdirSync(build,{recursive:true});
const root=fs.mkdtempSync(path.join(build,"s31-preview-"));
const file=path.join(root,"test.html");
let html=fs.readFileSync("tools/layout_editor.html","utf8");
html=html.replace("<script>","<script>window.testErrors=[];window.onerror=msg=>testErrors.push(msg);")
  .replace("  setZoom(1.25);","  window.v6Test={generateExportJson,sanitizeImportedTheme};\n  setZoom(1.25);")
  .replace("</body>",()=>'<script>('+exercise.toString()+')().catch(e=>({error:String(e.stack),errors:testErrors})).then(res=>{const o=document.createElement("output");o.id="test-result";o.hidden=true;o.textContent=btoa(unescape(encodeURIComponent(JSON.stringify(res))));document.body.append(o);});</script></body>');
fs.writeFileSync(file,html);
const exe=process.env.EDGE_PATH || "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe";
const profile=path.join(root,"profile");
const url=pathToFileURL(file).href;
const edge=spawn(exe,["--headless=new","--disable-gpu","--disable-background-networking","--no-first-run",
  "--no-default-browser-check","--remote-debugging-port=0","--user-data-dir="+profile,
  "--window-size=1300,960",url],{windowsHide:true,stdio:["ignore","ignore","pipe"]});
let edgeError="";
edge.stderr.on("data",chunk=>{edgeError=(edgeError+chunk).slice(-1500);});
edge.on("error",error=>{edgeError=String(error);});
const deadline=Date.now()+40000;
let socket;
try {
  const activePort=path.join(profile,"DevToolsActivePort");
  let page;
  while (!page && Date.now()<deadline && !edge.exitCode && edge.pid) {
    if (fs.existsSync(activePort)) {
      const port=Number(fs.readFileSync(activePort,"utf8").split(/\r?\n/)[0]);
      if (port) {
        const tabs=await (await fetch("http://127.0.0.1:"+port+"/json/list")).json();
        page=tabs.find(tab=>tab.url===url);
      }
    }
    if (!page) await delay(50);
  }
  if (!page) throw new Error("Edge test page unavailable. Exit "+edge.exitCode+" "+edgeError);
  socket=new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((resolve,reject)=>{
    socket.addEventListener("open",resolve,{once:true});
    socket.addEventListener("error",reject,{once:true});
  });
  let nextId=0;
  function command(method,params={}) {
    const id=++nextId;
    return new Promise((resolve,reject)=>{
      function receive(event) {
        const response=JSON.parse(event.data);
        if (response.id!==id) return;
        socket.removeEventListener("message",receive);
        clearTimeout(timeout);
        if (response.error) reject(new Error(response.error.message));
        else resolve(response.result);
      }
      socket.addEventListener("message",receive);
      const timeout=setTimeout(()=>{
        socket.removeEventListener("message",receive);
        reject(new Error("Edge command timeout: "+method));
      },5000);
      socket.send(JSON.stringify({id,method,params}));
    });
  }
  let encoded, stage;
  while (!encoded && Date.now()<deadline) {
    const {result}=await command("Runtime.evaluate",{
      expression:'[document.querySelector("#test-result")?.textContent,document.body?.dataset.testStage]',
      returnByValue:true
    });
    [encoded,stage]=result.value;
    if (!encoded) await delay(50);
  }
  if (!encoded) throw new Error("Browser test timed out at "+stage+" "+edgeError);
  const result=JSON.parse(Buffer.from(encoded,"base64").toString());
  if(result.error) throw new Error(result.error+" "+result.errors);
  const screenshot=await command("Page.captureScreenshot",{format:"png"});
  fs.writeFileSync(path.join(build,"settings-v6.png"),Buffer.from(screenshot.data,"base64"));
  for(const workspace of ["openImages","openDevices"]){
    await command("Runtime.evaluate",{expression:'document.getElementById("'+workspace+'").click();window.scrollTo(0,0)'});
    await delay(180);
    const shot=await command("Page.captureScreenshot",{format:"png"});
    fs.writeFileSync(path.join(build,workspace+".png"),Buffer.from(shot.data,"base64"));
  }
  fs.writeFileSync(path.join(build,"default-v6.json"),result.defaults);
  fs.writeFileSync(path.join(build,"preset-v7.json"),JSON.stringify(result.presetFixture));
  fs.writeFileSync(path.join(build,"edited-v6.json"), JSON.stringify(result.edited));
  const zip=Buffer.from(result.petZip,"base64");
  const entries=readStoredZip(zip);
  for(const [name,data] of entries) {
    if (name==="config/pet.json") assert.equal(JSON.parse(data).name,"新桃桃");
    else if (name.endsWith(".gif")) assert.deepEqual(data,Buffer.from(result.animated,"base64"));
    else assert.equal(data.subarray(0,8).toString("hex"),"89504e470d0a1a0a");
  }
  assert.deepEqual([...entries.keys()],["config/pet.json","pet/idle.png","pet/momo-happy.png","pet/momo-sleep.gif"]);
  fs.writeFileSync(path.join(build,"tested-pet.zip"),zip);
  const starterZip=Buffer.from(result.starterZip,"base64");
  const starterEntries=readStoredZip(starterZip);
  const starterCard=JSON.parse(starterEntries.get("config/pet.json"));
  assert.equal(starterCard.id,"xiaozhi");
  assert.equal(starterEntries.size,6);
  for(const [pose,name] of Object.entries(starterCard.portrait)) {
    assert.ok(starterCard.pose_lines[pose]);
    const png=starterEntries.get("pet/"+name);
    assert.equal(png.subarray(0,8).toString("hex"),"89504e470d0a1a0a");
    assert.equal(png[25],6,"RGBA portrait: "+name);
    assert.ok(png.readUInt32BE(16)<=220 && png.readUInt32BE(20)<=170 && png.length<=128*1024);
  }
  fs.writeFileSync(path.join(build,"xiaozhi-pet.zip"),starterZip);
  const embedded=fs.readFileSync("main/theme.json","utf8");
  assert.ok(result.defaults===embedded,"embedded theme differs from editor export");
  fs.writeFileSync(path.join(build,"theme_bytes.inc"),Array.from(Buffer.from(embedded)).join(",")+",");
  console.log("PASS "+result.checks+" checks + byte-identical embedded theme");
} finally {
  if(socket?.readyState===WebSocket.OPEN) {
    socket.send(JSON.stringify({id:999999,method:"Browser.close"}));
    await delay(700);
  }
  socket?.close();
  if (edge.pid && edge.exitCode===null && edge.signalCode===null) {
    const exited=new Promise(resolve=>edge.once("exit",resolve));
    edge.kill();
    await exited;
  }
  try {fs.rmSync(root,{recursive:true,force:true,maxRetries:6,retryDelay:100});}
  catch(err){console.warn("Temporary Edge profile still locked:",err.code);}
}
