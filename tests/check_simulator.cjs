// 仅在无头浏览器测试本地合成图，不启动 AMCap，不请求摄像头或网络。
const { chromium }=require('playwright'), path=require('path'), fs=require('fs');
const { pathToFileURL }=require('url');
const assert=require('node:assert/strict');
(async()=>{
 const home=path.resolve(process.argv[2]||'build/offline');
 const browser=await chromium.launch({channel:process.env.BROWSER_CHANNEL || 'msedge',headless:true,
    args:['--disable-gpu','--disable-background-networking','--disable-sync','--no-first-run']});
 try{
 const page=await browser.newPage({viewport:{width:1400,height:960},reducedMotion:'reduce',offline:true});
 const errors=[];
 page.on('pageerror',e=>errors.push(e.message));
 page.setDefaultTimeout(4000);
 await page.goto(pathToFileURL(path.join(home,'SC2336_IQ3.html')).href);
 const metrics=()=>page.evaluate(()=>{
    const px=document.getElementById('after').getContext('2d').getImageData(0,0,960,540).data;
    let gray=0,balance=0,chroma=0,contrast=0,edge=0;
    const Y=(x,y)=>{const k=(y*960+x)*4;return (px[k]+2*px[k+1]+px[k+2])/4};
    for(let x=250;x<660;x++){gray+=Y(x,220);let k=(220*960+x)*4;balance+=px[k]-px[k+2]}
    for(let x=45;x<911;x++){const k=(130*960+x)*4;chroma+=Math.max(...px.slice(k,k+3))-Math.min(...px.slice(k,k+3))}
    for(let y=285;y<480;y++)for(let x=55;x<578;x++)edge+=Math.abs(Y(x,y)-Y(x+1,y));
    return {redGreen:px[(130*960+200)*4]-px[(130*960+200)*4+1],gray:gray/410,balance:balance/410,chroma:chroma/866,contrast:Y(670,220)-Y(270,220),
       edge:edge/(523*195),diff:Number(document.getElementById('changed').textContent.match(/\d+\.\d+/)[0])};
 });
 // 用离线图像生成一帧 1080p 测试载荷，专供单口升级前后 JPEG 传输夹具。
 const jpeg=await page.evaluate(()=>{
    const c=document.createElement('canvas');c.width=1920;c.height=1080;
    c.getContext('2d').drawImage(document.getElementById('after'),0,0,1920,1080);
    return c.toDataURL('image/jpeg',.82).split(',')[1];
 });
 fs.writeFileSync(path.join(home,'synthetic.jpg'),Buffer.from(jpeg,'base64'));
 const baseline=await metrics();
 assert.equal(baseline.diff,0);
 assert.equal(await page.locator('input[type=range]').count(),10);
 const rows={baseline};
 for(const [id,field,sign] of [[3,'edge',1],[1,'contrast',1],[2,'chroma',-1],[0,'gray',1],[4,'balance',1],[6,'gray',-1],[8,'redGreen',1],[9,'gray',1],[10,'gray',1]]){
    await page.click('nav button[data-id="'+id+'"]');
    const sample=await metrics(); rows[id]=sample;
    assert((sample[field]-baseline[field])*sign>0,field);
    assert(sample.diff>0);
    if(id===3) await page.screenshot({path:path.join(home,'preview.png'),fullPage:true});
    await page.click('#reset');
    assert.deepEqual(await metrics(),baseline);
    if(id===4||id===6||id===10) {
        assert(await page.isDisabled('#v'+id));await page.click('#auto'+(id===10?6:id));
        assert(!(await page.isDisabled('#v'+id)));
    }
    const slider=page.locator('#v'+id);
    await slider.press('Home');let low=await metrics();
    await slider.press('End');let high=await metrics();
    if(id===8) {assert.equal(low[field],high[field]);assert.notEqual(low[field],baseline[field]);} else assert.notEqual(low[field],high[field]);
    if(id===4||id===6){await page.click('#auto'+id);assert(await page.isDisabled('#v'+id));}
    await page.click('#reset');
    assert.deepEqual(await metrics(),baseline);
    console.log('PASS',id,field,'low/baseline/high',[low[field],baseline[field],high[field]].map(n=>n.toFixed(3)).join(' / '));
 }
 await page.locator('#v3').press('ArrowRight');assert.equal(await page.locator('#v3').inputValue(),'53');
 await page.click('#view');assert(await page.isHidden('#split'));await page.click('#view');assert(await page.isVisible('#split'));
 await page.click('#pause');
 const start=await page.evaluate(()=>turn);await page.waitForTimeout(510);assert(await page.evaluate(()=>turn)>start);await page.click('#pause');
 for(const width of [1280,960,770,390]){
   await page.setViewportSize({width,height:860});
   assert(await page.evaluate(()=>document.documentElement.scrollWidth)<=width);
 }
 assert.deepEqual(errors,[]);
 fs.writeFileSync(path.join(home,'pixel_checks.json'),JSON.stringify({test:'synthetic canvas only',rows},null,2));
 console.log('PASS auto interlocks, reset, split, motion, 4 viewport sizes, no page errors');
 }finally{await browser.close()}
})().catch(e=>{console.error(e);process.exitCode=1});
