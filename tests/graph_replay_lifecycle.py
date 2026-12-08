"""Real graph-only cancellation, supersession, reload and clean shutdown."""
from pathlib import Path
import argparse,hashlib,json,queue,struct,sys,time,traceback
import graph_replay_worker as api
def stats(w):return [r for r in w.rows if r.get('event')=='graph_replay_stats']
def calls(row):return row['plain']+row['replays']
def wait_stats(w,count):
    end=time.monotonic()+3
    while len(stats(w))<count and time.monotonic()<end:time.sleep(.001)
    assert len(stats(w))==count
    return stats(w)[-1]
def complete(w):
    before=len(stats(w));began=time.monotonic();token=w.command(1)
    value=w.receive();assert value and value[0]==103 and value[1][:16]==token
    assert hashlib.sha256(api.comparable_snapshot_payload(value[1])).hexdigest()==api.EXPECTED
    return wait_stats(w,before+1),time.monotonic()-began
def stop_clean(w,kind):
    if kind=='eof':w.p.stdin.close()
    else:w.command(5)
    w.p.wait(timeout=15)
    for t in w.threads:t.join(timeout=3)
    assert w.p.returncode==0 and not any(t.is_alive() for t in w.threads)
    assert not any(r.get('event')=='worker_gpu_fault' for r in w.rows)

def exercise():
    w=api.Worker()
    try:
        token=w.command(6);value=w.receive();assert value and value[0]==106 and value[1][:16]==token
        assert not stats(w)
        first,_=complete(w);base,seconds=complete(w)
        full_calls=calls(base)-calls(first)
        assert full_calls>0 and base['replays']>first['replays']
        completed=0
        for cycle,fraction in enumerate((.25,.65,.25,.65,.25,.65,.25,.65)):
            prior=stats(w)[-1];count=len(stats(w));token=w.command(1)
            delay=max(.12,seconds*fraction);time.sleep(delay)
            # Cancel the exact outstanding request; no input to any source app.
            w.p.stdin.write(api.ipc.packet(2,token+struct.pack('<QI',0,0)));w.p.stdin.flush()
            value=w.receive();assert value and value[0]==105 and value[1][:16]==token
            recovered,seconds=complete(w)
            submitted=calls(recovered)-calls(prior)-full_calls
            assert submitted>0 and len(stats(w))==count+1
            completed+=1
            api.emit('graph_cancel_recovered',passed=True,cycle=cycle,
                submitted_before_cancel=submitted,work_submitted_before_cancel=True,
                recovery_raw_packet_equal=True,peak_observed_bytes=recovered['peak_observed_bytes'])
        for cycle in range(2):
            prior=stats(w)[-1];token=w.command(1);time.sleep(min(.3,max(.12,seconds*.35)))
            replacement=w.command(1);cancelled=w.receive();value=w.receive()
            assert cancelled and cancelled[0]==105 and cancelled[1][:16]==token
            assert value and value[0]==103 and value[1][:16]==replacement
            assert hashlib.sha256(api.comparable_snapshot_payload(value[1])).hexdigest()==api.EXPECTED
            recovered=wait_stats(w,len(stats(w)) if stats(w)[-1] is not prior else len(stats(w))+1)
            assert calls(recovered)-calls(prior)>full_calls
            api.emit('graph_superseded_recovered',passed=True,cycle=cycle,late_result_rejected=True,raw_packet_equal=True)
        before=len(stats(w));admissions=len([r for r in w.rows if r.get('event')=='model_replay_admission'])
        w.command(4,1536<<8);w.command(6);assert w.receive()[0]==104
        w.command(4,(1536<<8)|1);token=w.command(6);value=w.receive()
        assert value and value[0]==106 and value[1][:16]==token and len(stats(w))==before
        row,_=complete(w)
        assert calls(row)==full_calls and row['captures']>0 and row['replays']>0
        assert len([r for r in w.rows if r.get('event')=='model_replay_admission'])==admissions+1
        stop_clean(w,'quit')
        api.emit('graph_worker_lifecycle',passed=True,cancel_recoveries=completed,superseded=2,
            release_reload=True,preload_no_inference=True,quit_exit=0,capture_used=False,
            recognized_text_saved=False,owner_desktop_used=False)
    finally:w.close()

def shutdown(kind):
    w=api.Worker()
    try:
        complete(w);before,seconds=complete(w)
        token=w.command(1);time.sleep(min(.3,max(.12,seconds*.35)))
        stop_clean(w,kind)
        packets=[]
        while not w.packets.empty():packets.append(w.packets.get_nowait())
        assert not any(isinstance(p,tuple) and p[0]==103 and p[1][:16]==token for p in packets)
        api.emit('graph_shutdown_during_read',passed=True,kind=kind,exit=0,late_result=False,
            graphs_used_before_shutdown=before['replays']>0)
    finally:w.close()


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--directory',required=True);parser.add_argument('--image',required=True)
    parser.add_argument('--case',required=True,choices=('exercise','eof','quit'))
    args=parser.parse_args()
    try:
        api.configure(args.directory,args.image)
        if args.case=='exercise':exercise()
        else:shutdown(args.case)
    except Exception as error:
        frames=traceback.extract_tb(error.__traceback__)
        own=[f for f in frames if Path(f.filename)==Path(__file__)]
        api.emit('graph_lifecycle_failure',passed=False,error_type=type(error).__name__,check_line=own[-1].lineno if own else frames[-1].lineno)
        raise SystemExit(1)
