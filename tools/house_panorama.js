import {PROJECTIONS,fieldAngle,imageRadius,imageCircleRadius,halfFieldLimit} from "./marble_projection.js";
import {createViewerEye,meterImage} from "./viewer_eye.js";

const PI=Math.PI, TAU=2*PI, GATE=.024;
const clamp=(v,lo,hi)=>Math.max(lo,Math.min(hi,v));
const dot=(a,b)=>a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
const linear=c=>c<=.04045?c/12.92:((c+.055)/1.055)**2.4;
const srgb=c=>c<=.0031308?12.92*c:1.055*c**(1/2.4)-.055;

// CPU panorama projection. Fixed view directions reuse sampling coordinates
// across video frames; only a change in lens, orientation or resolution
// requires reprojecting the camera rays.
export class PanoramaViewer {
  constructor(canvas,controls) {
    this.canvas=canvas;
    this.context=canvas.getContext("2d",{alpha:false,willReadFrequently:true});
    if(!this.context)throw Error("Canvas 2D is required for panoramic viewing");
    this.sourceCanvas=document.createElement("canvas");
    this.sourceContext=this.sourceCanvas.getContext("2d",{willReadFrequently:true});
    this.meterCanvas=document.createElement("canvas");
    this.meterContext=this.meterCanvas.getContext("2d",{willReadFrequently:true});
    this.yaw=this.pitch=0;
    this.imageReady=false;
    this.eye=createViewerEye();
    this.eyeSwitch=controls.querySelector('input[type="checkbox"]');
    this.mode=controls.querySelector("select");
    this.focal=controls.querySelector('input[type="range"]');
    this.meterAt=this.eyeTimer=0;
    this.lensKey=this.mappingKey="";
    for(const name of PROJECTIONS)this.mode.add(new Option(name[0].toUpperCase()+name.slice(1),name));
    this.mode.value="equisolid";
    this.mode.addEventListener("change",()=>this.updateLens());
    this.focal.addEventListener("input",()=>this.updateLens());
    this.eyeSwitch?.addEventListener("change",()=>this.draw());
    let wheelRemainder=0;
    canvas.addEventListener("wheel",event=>{
      if(event.ctrlKey)return;
      event.preventDefault();
      // A wheel detent commonly arrives as 100 pixels or three lines.
      const detents=event.deltaY/(event.deltaMode===1?3:event.deltaMode===2?1:100);
      if(!Number.isFinite(detents)||!detents)return;
      if(wheelRemainder*detents<0)wheelRemainder=0;
      wheelRemainder+=detents;
      const steps=Math.trunc(wheelRemainder);
      if(!steps)return;
      wheelRemainder-=steps;
      const focal=Number(this.focal.value),step=Number(this.focal.step)||1;
      const next=clamp(focal-steps*step,Number(this.focal.min),Number(this.focal.max));
      if(next!==focal){this.focal.value=String(next);this.focal.dispatchEvent(new Event("input"));}
      if(next===Number(this.focal.min)||next===Number(this.focal.max))wheelRemainder=0;
    },{passive:false});
    let pointer=null;
    this.dragging=false;
    this.lastManualLook=-Infinity;
    canvas.addEventListener("pointerdown",event=>{
      pointer={id:event.pointerId,x:event.clientX,y:event.clientY};
      this.dragging=true;
      this.lastManualLook=performance.now();
      canvas.setPointerCapture(event.pointerId);
    });
    canvas.addEventListener("pointermove",event=>{
      if(!pointer||pointer.id!==event.pointerId)return;
      this.yaw-=(event.clientX-pointer.x)*.005;
      this.pitch=clamp(this.pitch+(event.clientY-pointer.y)*.005,-PI/2,PI/2);
      pointer.x=event.clientX;pointer.y=event.clientY;
      this.lastManualLook=performance.now();
      this.draw();
    });
    const release=()=>{if(pointer)this.lastManualLook=performance.now();pointer=null;this.dragging=false;};
    canvas.addEventListener("pointerup",release);
    canvas.addEventListener("pointercancel",release);
    canvas.addEventListener("lostpointercapture",release);
    new ResizeObserver(()=>this.updateLens()).observe(canvas);
  }

  async load(blob,accept=()=>true){
    const image=await createImageBitmap(blob);
    try{
      if(!accept())return false;
      this.upload(image,false);this.updateLens();return true;
    }finally{image.close();}
  }

  upload(image,dynamic=true){
    const width=image.videoWidth||image.width,height=image.videoHeight||image.height;
    if(!width||!height)return;
    this.dynamic=dynamic;
    if(image instanceof ImageData)this.source=image;
    else{
      if(this.sourceCanvas.width!==width||this.sourceCanvas.height!==height){
        this.sourceCanvas.width=width;this.sourceCanvas.height=height;
      }
      this.sourceContext.drawImage(image,0,0,width,height);
      this.source=this.sourceContext.getImageData(0,0,width,height);
    }
    this.imageReady=true;
  }

  basis(){
    const cy=Math.cos(this.yaw),sy=Math.sin(this.yaw),cp=Math.cos(this.pitch),sp=Math.sin(this.pitch);
    return {f:[-sy*cp,sp,cy*cp],r:[-cy,0,-sy],u:[sy*sp,cp,-cy*sp]};
  }
  viewDirection(){return this.basis().f;}

  followTravel(direction,seconds){
    if(!direction||!Number.isFinite(seconds)||seconds<=0||this.dragging||performance.now()-this.lastManualLook<900)return;
    const horizontal=Math.hypot(direction[0],direction[2]);
    if(horizontal<1e-6)return;
    const targetYaw=Math.atan2(-direction[0],direction[2]);
    const turn=Math.atan2(Math.sin(targetYaw-this.yaw),Math.cos(targetYaw-this.yaw));
    const dt=Math.min(seconds,.25),blend=1-Math.exp(-dt/.45);
    this.yaw+=clamp(turn*blend,-3.2*dt,3.2*dt);
    const targetPitch=Math.atan2(direction[1],horizontal);
    this.pitch=clamp(this.pitch+(targetPitch-this.pitch)*blend*.65,-PI/2,PI/2);
  }

  async orient(direction,duration=450){
    if(!direction)return;
    const targetYaw=Math.atan2(-direction[0],direction[2]),targetPitch=Math.asin(clamp(direction[1],-1,1));
    const startYaw=this.yaw,startPitch=this.pitch;
    const difference=Math.atan2(Math.sin(targetYaw-startYaw),Math.cos(targetYaw-startYaw)),start=performance.now();
    const lastManualLook=this.lastManualLook;
    await new Promise(resolve=>{
      const step=now=>{
        if(this.dragging||this.lastManualLook!==lastManualLook){resolve();return;}
        const t=Math.min(1,(now-start)/duration),s=t*t*(3-2*t);
        this.yaw=startYaw+difference*s;this.pitch=startPitch+(targetPitch-startPitch)*s;this.draw();
        if(t<1)requestAnimationFrame(step);else resolve();
      };
      requestAnimationFrame(step);
    });
  }

  ray(clientX,clientY){
    const rect=this.canvas.getBoundingClientRect();
    const fx=((clientX-rect.left)/rect.width-.5)*GATE*rect.width/rect.height;
    const fy=(.5-(clientY-rect.top)/rect.height)*GATE;
    const radius=Math.hypot(fx,fy),focal=Number(this.focal.value)/1000;
    if(radius>imageCircleRadius(this.mode.value,focal))return null;
    const theta=fieldAngle(this.mode.value,radius,focal),{f,r,u}=this.basis();
    return f.map((value,i)=>value*Math.cos(theta)+(radius?(r[i]*fx+u[i]*fy)/radius*Math.sin(theta):0));
  }

  // Projection of an authored world direction, including nonrectilinear lenses.
  // PATHER owns the available actions; this function only locates their markers.
  project(direction){
    const length=Math.hypot(...direction);
    if(!length)return null;
    const v=direction.map(x=>x/length),{f,r,u}=this.basis();
    const theta=Math.acos(clamp(dot(v,f),-1,1)),{limit,closed}=halfFieldLimit(this.mode.value);
    if(theta>limit||(theta===limit&&!closed))return null;
    const radius=imageRadius(this.mode.value,theta,Number(this.focal.value)/1000);
    const dx=dot(v,r),dy=dot(v,u),radial=Math.hypot(dx,dy);
    if(radial<1e-10&&theta>1e-6)return null;
    const rect=this.canvas.getBoundingClientRect();
    const x=.5+(radial?dx/radial*radius:0)/(GATE*rect.width/rect.height);
    const y=.5-(radial?dy/radial*radius:0)/GATE;
    return x>=0&&x<=1&&y>=0&&y<=1?{x,y}:null;
  }

  updateLens(){
    this.focal.setAttribute("aria-valuetext",`${this.focal.value} mm`);
    this.focal.title=`${this.focal.value} mm`;
    this.lensKey="";
    this.draw();
  }

  prepareMapping(){
    const rect=this.canvas.getBoundingClientRect();
    if(!rect.width||!rect.height)return false;
    const maxWidth=this.dynamic?640:1280;
    const width=Math.max(1,Math.min(maxWidth,Math.round(rect.width*devicePixelRatio)));
    const height=Math.max(1,Math.round(width*rect.height/rect.width));
    const mode=this.mode.value,focal=Number(this.focal.value)/1000;
    const lensKey=[width,height,mode,focal].join("/");
    if(lensKey!==this.lensKey){
      this.canvas.width=width;this.canvas.height=height;
      this.output=this.context.createImageData(width,height);
      this.local=new Float32Array(width*height*3);
      const circle=imageCircleRadius(mode,focal),gateWidth=GATE*width/height;
      for(let y=0,i=0;y<height;y++)for(let x=0;x<width;x++,i+=3){
        const fx=((x+.5)/width-.5)*gateWidth,fy=(.5-(y+.5)/height)*GATE,radius=Math.hypot(fx,fy);
        if(radius>circle){this.local[i]=NaN;continue;}
        const theta=fieldAngle(mode,radius,focal),radial=radius?Math.sin(theta)/radius:0;
        this.local[i]=fx*radial;this.local[i+1]=fy*radial;this.local[i+2]=Math.cos(theta);
      }
      this.lensKey=lensKey;this.mappingKey="";
    }
    const sw=this.source.width,sh=this.source.height;
    const mappingKey=[lensKey,this.yaw,this.pitch,sw,sh].join("/");
    if(mappingKey===this.mappingKey)return true;
    const {f,r,u}=this.basis(),count=width*height;
    this.mapX=new Float32Array(count);this.mapY=new Float32Array(count);
    for(let index=0,i=0;index<count;index++,i+=3){
      const a=this.local[i],b=this.local[i+1],c=this.local[i+2];
      if(!Number.isFinite(a)){this.mapX[index]=-1;continue;}
      const x=r[0]*a+u[0]*b+f[0]*c,y=u[1]*b+f[1]*c,z=r[2]*a+u[2]*b+f[2]*c;
      const longitude=Math.atan2(-x,z),latitude=Math.asin(clamp(y,-1,1));
      // Equirectangular pixels describe samples at texel centres.
      this.mapX[index]=((longitude/TAU+.5)*sw-.5+sw)%sw;
      this.mapY[index]=clamp((.5-latitude/PI)*sh-.5,0,sh-1);
    }
    this.mappingKey=mappingKey;
    return true;
  }

  draw(){
    if(this.canvas.hidden||!this.imageReady||!this.prepareMapping())return;
    this.eye.adapting=this.eyeSwitch?.checked??true;
    const gain=this.eye.adapting?this.eye.gain(1):1;
    const lut=Uint8ClampedArray.from({length:256},(_,i)=>255*srgb(clamp(linear(i/255)*gain,0,1)));
    const src=this.source.data,dst=this.output.data,sw=this.source.width,sh=this.source.height;
    const width=this.output.width, height=this.output.height;
    const wrappedDelta=(a,b)=>((a-b+sw*1.5)%sw)-sw*.5;
    const sample=(sx,sy,channel)=>{
      sx=(sx+sw)%sw;sy=clamp(sy,0,sh-1);
      const x=Math.floor(sx),y=Math.floor(sy),nx=(x+1)%sw,ny=Math.min(y+1,sh-1);
      const tx=sx-x,ty=sy-y,a=(y*sw+x)*4+channel,b=(y*sw+nx)*4+channel;
      const c=(ny*sw+x)*4+channel,d=(ny*sw+nx)*4+channel;
      const top=src[a]+(src[b]-src[a])*tx,bottom=src[c]+(src[d]-src[c])*tx;
      return top+(bottom-top)*ty;
    };
    for(let i=0,o=0;i<this.mapX.length;i++,o+=4){
      const sx=this.mapX[i],sy=this.mapY[i];
      if(sx<0){dst[o]=dst[o+1]=dst[o+2]=0;dst[o+3]=255;continue;}
      // Estimate the projected source footprint from neighbouring rays.
      // When minifying, integrate four quarter-pixel samples; otherwise
      // bilinear reconstruction is sufficient. Applies to moving frames too.
      const right=i%width<width-1?i+1:i-1;
      const down=i<width*(height-1)?i+width:i-width;
      const rx=right>=0&&this.mapX[right]>=0?wrappedDelta(this.mapX[right],sx)*.25:0;
      const ry=right>=0&&this.mapX[right]>=0?(this.mapY[right]-sy)*.25:0;
      const dx=down>=0&&this.mapX[down]>=0?wrappedDelta(this.mapX[down],sx)*.25:0;
      const dy=down>=0&&this.mapX[down]>=0?(this.mapY[down]-sy)*.25:0;
      const minifying=Math.max(rx*rx+ry*ry,dx*dx+dy*dy)>.0625;
      for(let channel=0;channel<3;channel++){
        const value=minifying?.25*(sample(sx-rx-dx,sy-ry-dy,channel)+sample(sx+rx-dx,sy+ry-dy,channel)+
          sample(sx-rx+dx,sy-ry+dy,channel)+sample(sx+rx+dx,sy+ry+dy,channel)):sample(sx,sy,channel);
        dst[o+channel]=lut[Math.round(value)];
      }
      dst[o+3]=255;
    }
    this.context.putImageData(this.output,0,0);
    this.canvas.dispatchEvent(new Event("marble-view"));
    const now=performance.now()/1000;
    if(this.eye.adapting&&now-this.meterAt>=.2){
      const scale=96/Math.max(this.canvas.width,this.canvas.height);
      const w=Math.max(3,Math.round(this.canvas.width*scale)),h=Math.max(3,Math.round(this.canvas.height*scale));
      this.meterCanvas.width=w;this.meterCanvas.height=h;
      this.meterContext.drawImage(this.canvas,0,0,w,h);
      this.eye.adapt(meterImage(this.meterContext.getImageData(0,0,w,h).data,w,h,this.eye.hotPercent),
        this.meterAt?Math.min(1,now-this.meterAt):0);
      this.meterAt=now;
    }
    if(this.eye.adapting&&!this.eyeTimer)this.eyeTimer=setTimeout(()=>{this.eyeTimer=0;this.draw();},200);
  }
}

