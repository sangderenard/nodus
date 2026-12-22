// Optional GPU participation. The ordinary CPU panorama viewer never loads
// this module unless the participant explicitly enables browser rendering.
// It forwards the native grant and the existing Nodus Link work protocol.
export function mountBrowserPreview({button,canvas,serverCanvas,status,request,nativeFrame,identity,requestView=()=>{},live=false,credential="",hasNode=()=>false,onReady=()=>{},onStop=()=>{}}) {
  let volunteer=null,preview=null,joining=false,received=0,lastNode=null,session=null;
  const sleeper=ms=>new Promise(resolve=>setTimeout(resolve,ms));
  const decode=base64=>Uint8Array.from(atob(base64),value=>value.charCodeAt(0));
  const socketUrl=path=>{const url=new URL(path,location.origin);url.protocol=location.protocol==='https:'?'wss:':'ws:';return url.href;};
  const stop=()=>{
    volunteer?.close();preview?.close();volunteer=null;preview=null;joining=false;button.textContent=live?'Play live (browser shader)':'Offer browser GPU';button.disabled=false;onStop();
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
    if(volunteer||joining){if(!live){stop();status.textContent='Browser GPU participation stopped.';}return;}
    joining=true;button.disabled=true;status.textContent='Qualifying the compiled Studio shader…';received=0;
    try {
      const [{createStudioPhongPreviewWorker},{NodusLibraryVolunteer},vertexSource,fragmentSource]=await Promise.all([
        import('./render-client/studio_phong_preview_worker.js'),import('./render-client/nodus_library_volunteer.js'),
        request('/api/render/shaders/studio.vert.glsl',{background:true}).then(response=>response.text()),
        request('/api/render/shaders/studio.frag.glsl',{background:true}).then(response=>response.text())]);
      // Program identity is the placed Studio albedo qualification program.
      // The native grant supplies the same identity for this exact loan.
      const program=0x535450524556n.toString();
      preview=await createStudioPhongPreviewWorker({canvas,vertexSource,fragmentSource,programId:program});
      const admitted=await request('/api/render/volunteer',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({identity,...(live?{mode:hasNode()?2:1,credential}:{})}),background:true}).then(r=>r.json());
      session=admitted.session;let grant=null;
      for(let i=0;i<80&&joining;i++) {
        const response=await request(admitted.result,{background:true});
        if(response.status===202){await sleeper(250);continue;}
        grant=await response.json();break;
      }
      if(!joining)return;
      if(!grant||grant.program!==program||!grant.status)throw Error('Native browser volunteer grant unavailable');
      volunteer=new NodusLibraryVolunteer({controlUrl:socketUrl(grant.control_path),bulkUrl:socketUrl(grant.bulk_path),
        controlTicket:decode(grant.control_ticket),bulkTicket:decode(grant.bulk_ticket),account:grant.account,program,qualified:true,
        execute:async work=>{const result=await preview.execute(work);lastNode=result.node;if(!live||received>=2)canvas.hidden=false;return result;},
        onReceipt({id,accepted}){
          if(!accepted){status.textContent=`Native library refused work ${id}.`;return;}
          received++;status.textContent=lastNode?.take?`Game albedo preview · native node ${lastNode.take} · ${received} work receipts`:
            `Qualified Studio preview · ${received} native work receipts (last ${id})`;
          if(received===2)requestView();if(live){if(received===3)onReady(session);}else serverResult();
        },
        onError(error){status.textContent=error.message;stop();}});
      joining=false;button.disabled=false;button.textContent=live?'Live browser renderer connected':'Stop browser GPU';if(live)button.disabled=true;status.textContent='Waiting for a native library render loan…';
    }catch(error){stop();status.textContent=error.message;}
  });
  window.addEventListener('pagehide',stop);
  return stop;
}
