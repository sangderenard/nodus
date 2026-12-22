// Optional GPU participation. The ordinary CPU panorama viewer never loads
// this module unless the participant explicitly enables browser rendering.
// It forwards the native grant and the existing Nodus Link work protocol.
export function mountBrowserPreview({button,canvas,serverCanvas,status,request,nativeFrame,identity,requestView=()=>{},live=false,credential="",hasNode=()=>false,onReady=()=>{},onStop=()=>{}}) {
  let volunteer=null,preview=null,joining=false,received=0,lastNode=null,session=null,attempt=0,timer=null,stage='',stageStarted=0;
  const sleeper=ms=>new Promise(resolve=>setTimeout(resolve,ms));
  const decode=base64=>Uint8Array.from(atob(base64),value=>value.charCodeAt(0));
  const socketUrl=path=>{const url=new URL(path,location.origin);url.protocol=location.protocol==='https:'?'wss:':'ws:';return url.href;};
  const frames=()=>Math.max(0,received-2);
  const report=()=>{status.textContent=`${received<2?`Shader qualification ${received}/2`:live?`Live frames ${frames()}`:`Recorded preview frames ${frames()}`} · ${stage} (${Math.floor((performance.now()-stageStarted)/1000)} s)`;};
  const progress=(message)=>{stage=message;stageStarted=performance.now();report();};
  const stop=()=>{
    ++attempt;clearInterval(timer);timer=null;const connection=volunteer;volunteer=null;connection?.close();preview?.close();preview=null;joining=false;button.textContent=live?'Play live (browser shader)':'Render recorded preview';button.disabled=false;onStop();
  };
  const serverResult=async()=>{
    // This is the last native server-published qualification frame; the
    // browser's actual accepted work identity is reported from Link itself.
    try {
      for(let i=0;i<15&&volunteer;i++) {
        const response=await request('/api/render/volunteer/frame',{background:true});
        if(response.status===204){await sleeper(300);continue;}
        const native=nativeFrame(await response.arrayBuffer());
        if(native.dtype!==7||native.rank!==3||native.dimensions[2]!==4)throw Error('Invalid native browser preview frame');
        const [height,width]=native.dimensions;
        if(width!==serverCanvas.width)serverCanvas.width=width;if(height!==serverCanvas.height)serverCanvas.height=height;
        const rgba=new Uint8ClampedArray(native.body);
        if(rgba.length!==width*height*4)throw Error('Incorrect browser preview extent');
        serverCanvas.getContext('2d').putImageData(new ImageData(rgba,width,height),0,0);serverCanvas.hidden=false;return;
      }
    }catch(error){status.textContent+=` · server preview ${error.message}`;}
  };
  button.addEventListener('click',async()=>{
    if(volunteer||joining){stop();status.textContent='Browser rendering stopped.';return;}
    joining=true;const joinAttempt=++attempt;button.disabled=false;button.textContent='Cancel rendering';received=0;progress('Loading the compiled Studio shader');timer=setInterval(report,1000);
    try {
      const [{createStudioPhongPreviewWorker},{NodusLibraryVolunteer},vertexSource,fragmentSource]=await Promise.all([
        import('./render-client/studio_phong_preview_worker.js'),import('./render-client/nodus_library_volunteer.js'),
        request('/api/render/shaders/studio.vert.glsl',{background:true}).then(response=>response.text()),
        request('/api/render/shaders/studio.frag.glsl',{background:true}).then(response=>response.text())]);
      // Program identity is the placed Studio albedo qualification program.
      // The native grant supplies the same identity for this exact loan.
      const program=0x535450524556n.toString();
      if(joinAttempt!==attempt)return;
      const renderer=await createStudioPhongPreviewWorker({canvas,vertexSource,fragmentSource,programId:program});
      if(joinAttempt!==attempt){renderer.close();return;}
      preview=renderer;
      progress('Requesting the native browser worker');
      const admitted=await request('/api/render/volunteer',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({identity,...(live?{mode:hasNode()?2:1,credential}:{})}),background:true}).then(r=>r.json());
      if(joinAttempt!==attempt)return;session=admitted.session;let grant=null;
      for(let i=0;i<80&&joinAttempt===attempt;i++) {
        const response=await request(admitted.result,{background:true});
        if(joinAttempt!==attempt)return;if(response.status===202){await sleeper(250);continue;}
        grant=await response.json();break;
      }
      if(!joining||joinAttempt!==attempt)return;
      if(!grant||grant.program!==program||!grant.status)throw Error('Browser worker unavailable. Stop another preview or live session and try again.');
      volunteer=new NodusLibraryVolunteer({controlUrl:socketUrl(grant.control_path),bulkUrl:socketUrl(grant.bulk_path),
        controlTicket:decode(grant.control_ticket),bulkTicket:decode(grant.bulk_ticket),account:grant.account,program,qualified:true,
        execute:async work=>{const result=await preview.execute(work);lastNode=result.node;if(!live||received>=2)canvas.hidden=false;return result;},
        onProgress({stage:phase,bytes,total}){
          if(phase==='receiving'){
            const amount=`${(bytes/1048576).toFixed(1)} / ${(total/1048576).toFixed(1)} MiB`;
            stage=`Receiving scene data ${amount}`;report();return;
          }
          progress(({loan:'Native render loan accepted',rendering:'Rendering on this browser',returning:'Returning rendered pixels',settling:'Waiting for native acceptance'})[phase]||phase);
        },
        onReceipt({id,accepted}){
          if(!accepted){progress(`Native library refused work ${id}; waiting for another loan`);return;}
          received++;
          if(received===2){progress(live?'Qualification complete; waiting for the live scene and actor':'Qualification complete; waiting for the recorded scene');requestView();}
          else if(received>2){progress(lastNode?.take?`Accepted recorded node ${lastNode.take}; waiting for next view`:'Native frame accepted; waiting for next view');}
          else progress('Waiting for second qualification frame');
          if(live){if(received===3){onReady(session);button.textContent='Live browser renderer connected';button.disabled=true;report();}}else serverResult();
        },
        onClose(){if(joinAttempt===attempt){stop();status.textContent='Browser connection closed. Reconnect to resume.';}},
        onError(error){stop();status.textContent=error.message;}});
      joining=false;button.disabled=false;button.textContent=live?'Cancel live connection':'Stop recorded preview';progress('Waiting for a native library render loan');
    }catch(error){stop();status.textContent=error.message;}
  });
  window.addEventListener('pagehide',stop);
  return stop;
}
