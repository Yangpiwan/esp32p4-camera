// 只用合成灰片、合成斜边与外部的 Sharma 数据做离线数值校验。不打开用户照片。
const {chromium}=require("playwright"),{PNG}=require("pngjs"),fs=require("fs"),path=require("path"),assert=require("assert"),url=require("url");
(async()=>{
 const cases=fs.readFileSync(process.argv[2],"utf8").trim().split(/\r?\n/).map(s=>s.trim().split(/\s+/).map(Number));
 assert.equal(cases.length,34);
 const browser=await chromium.launch({headless:true,channel:"msedge",args:["--disable-background-networking"]});
 try {
 const page=await browser.newPage({viewport:{width:1200,height:850}});
 const errors=[];
 page.on("pageerror",e=>errors.push(e.message));
 await page.route(/^https?:/,r=>r.abort());
 await page.goto(url.pathToFileURL(path.join(__dirname,"quality220d.html")).href);
 const result=await page.evaluate(rows=>{
  const dif=rows.map(a=>Math.abs(a[6]-de00(a.slice(0,3),a.slice(3,6))));
  const white=lab([1,1,1],true);
  const w=96,h=128,data=new Uint8ClampedArray(w*h*4);
  function slant(sigma) {
    for(let j=0;j<h;j++)for(let i=0;i<w;i++){
        let x=i-48-.08*(j-64),v=0;
        for(let p=0;p<241;p++){
            let dx=(p-120)/20;
            if(x/sigma>dx)v+=Math.exp(-dx*dx/2)/20/Math.sqrt(2*Math.PI);
        }
        let val=255*(1.055*Math.pow(.12+.65*v,1/2.4)-.055);
        data.fill(val,4*(j*w+i),4*(j*w+i)+3);
    }
    return mtf(data,w,h);
  }
  let denied=false;try{refs("2,,4",1)}catch(e){denied=true}
  return {max:Math.max(...dif),index:dif.indexOf(Math.max(...dif)),white,edge1:slant(1),edge2:slant(2),denied};
 },cases);
 console.log(result);
 assert(result.max<.000051 && Math.abs(result.edge1-.1874)<.012 && Math.abs(result.edge2-.0937)<.01);
 assert(Math.abs(result.white[0]-100)<.001&&Math.abs(result.white[1])<.001&&Math.abs(result.white[2])<.001&&result.denied);
 const pic=new PNG({width:960,height:540});pic.data.fill(128);
 for(let j=3;j<pic.data.length;j+=4)pic.data[j]=255;
 await page.setInputFiles("#file",{name:"synthetic.png",mimeType:"image/png",buffer:PNG.sync.write(pic)});
 await page.waitForFunction(()=>document.getElementById("pic").width===960);
 const area=await page.locator("#pic").boundingBox();
 await page.mouse.move(area.x+12,area.y+12);await page.mouse.down();await page.mouse.move(area.x+area.width-12,area.y+area.height-12);await page.mouse.up();
 await page.click("#run");assert.equal(await page.locator("#body tr").count(),1);
 await page.selectOption("#mode","grid");
 await page.fill("#lab",Array(24).fill("53.585,0,0").join("\n"));
 await page.click("#run");assert.equal(await page.locator("#body tr").count(),25);
 assert((await page.locator("#msg").textContent()).includes("ΔE00 0.00"));
 const save=page.waitForEvent("download");await page.click("#csv");const download=await save;
 assert.equal(fs.readFileSync(await download.path(),"utf8").split("\n").length,26);
 await page.selectOption("#mode","edge");await page.click("#run");
 assert.equal(await page.locator("#body tr").count(),25);
 assert.equal(errors.length,0,errors.join("\n"));
 console.log("PASS 34 CIEDE2000 pairs, D50 white, two Gaussian edges, flat rejection, spot/24 patches and CSV. Synthetic only.");
 } finally {await browser.close()}
})().catch(e=>{console.error(e);process.exitCode=1});
