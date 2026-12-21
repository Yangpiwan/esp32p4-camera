// 在完全离线的 Edge 中核对页面、关键轨迹、调参控件及不同宽度。无外部请求。
const {chromium}=require("playwright"),fs=require("fs"),path=require("path"),assert=require("node:assert/strict");
const {pathToFileURL}=require("node:url");
(async()=>{
const b=await chromium.launch({channel:"msedge",headless:true,args:["--disable-gpu","--disable-background-networking","--no-first-run"]});
try{
const page=await b.newPage({offline:true,viewport:{width:1380,height:950}});
let errors=[];page.on("pageerror",e=>errors.push(String(e)));
page.on("request",req=>{if(/^https?:/.test(req.url()))errors.push(req.url())});
page.setDefaultTimeout(6000);
const dir=process.argv[2],evidence=process.argv[3];
await page.goto(pathToFileURL(path.join(dir,"00_J15单口升级与九项调参.html")).href);
await page.waitForFunction(()=>document.getElementById('picture').naturalWidth===1920);
assert.equal(await page.locator('#case option').count(),15);
await page.screenshot({path:path.join(evidence,'before.png'),fullPage:true});
await page.click('#go');await page.waitForTimeout(820);await page.click('#reset');assert.ok((await page.innerText('#n')).includes('0%'));
// 缩短回放等待，不改变仿真记录。
await page.evaluate(()=>{window.later=(f)=>setTimeout(f,1)});
const expected=JSON.parse(fs.readFileSync(path.join(evidence,'roundtrip.json'),'utf8'));
for(const row of expected) {
 const k=row.scenario;
 await page.selectOption('#case',k);await page.click('#go');
 await page.waitForFunction(()=>!document.getElementById('go').disabled);
 assert((await page.innerText("#n")).includes(row.written.toLocaleString('en-US')),k);
 const fail=await page.locator('#result.warn').count();assert.equal(fail,row.accepted?0:1,k);
 assert.equal(await page.innerText('#up'),row.accepted?'运行确认完成':row.rollback_request?'已请求回退':row.selected?'状态待复核':'停止 · 未切换');
 if(k==='normal')await page.screenshot({path:path.join(evidence,'accepted.png'),fullPage:true});
}
await page.click('#tune');
const tab=page.frameLocator('#tuning');await tab.locator('nav button[data-id="2"]').click();
assert.equal(await tab.locator('#v2').inputValue(),'0');await tab.locator('#reset').click();assert.equal(await tab.locator('#v2').inputValue(),'128');
assert.equal(await tab.locator('input[type=range]').count(),10);
const sharp=tab.locator('#v3');await sharp.press('ArrowRight');assert.equal(await sharp.inputValue(),'53');
await page.locator('nav button').nth(2).click();assert((await page.innerText('#panel2')).includes('Video Capture Filter'));
await page.locator('nav button').first().click();
for(let width of [1460,1050,780,390]){
 await page.setViewportSize({width,height:850});
 assert(await page.evaluate(()=>document.documentElement.scrollWidth<=innerWidth),width);
}
assert.deepEqual(errors,[]);console.log('PASS portable page, 15 traces, reset, IQ sliders, AMCap guide, 4 widths, no network');
}finally{await b.close()}})().catch(err=>{console.error(err);process.exitCode=1});
