package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

public class VideoSettingsTest {
    private final RemoteVideoSettings.Values first=new RemoteVideoSettings.Values(1,30,2),second=new RemoteVideoSettings.Values(0,60,1);
    private void same(RemoteVideoSettings.Values expected,RemoteVideoSettings.Values actual){assertEquals(expected.quality,actual.quality);assertEquals(expected.frameRate,actual.frameRate);assertEquals(expected.preference,actual.preference);assertEquals(expected.bitrateMbps,actual.bitrateMbps);}

    private org.json.JSONObject reply(long id,boolean accepted)throws Exception{
        return new org.json.JSONObject().put("type","deskhub_preview_status").put("version",1).put("request_id",id).put("accepted",accepted);
    }

    @Test public void bitrateAcknowledgementsMatchSentSettings()throws Exception{
        RemoteVideoSettings state=new RemoteVideoSettings(1);state.setSupported(true,true,true);
        RemoteVideoSettings.Values game=new RemoteVideoSettings.Values(1,144,0,20),office=new RemoteVideoSettings.Values(2,60,1,40);
        long gameId=state.begin(game),officeId=state.begin(office);
        state.receive(reply(officeId+1,true));assertTrue(state.pending);
        state.receive(game.status(officeId,true));assertTrue(state.pending); // Wrong protocol cannot confirm a subscription.
        state.receive(reply(gameId,true));same(game,state.applied);same(office,state.selection);
        state.receive(reply(officeId,false));same(game,state.selection);assertTrue(state.failed);
        long id=state.begin(office);state.expire(id);same(game,state.selection);
        state.receive(reply(id,true));same(office,state.selection);assertFalse(state.failed);
        id=state.begin(new RemoteVideoSettings.Values(2,60,1,0));state.receive(reply(id,true));assertEquals(0,state.applied.bitrateMbps);
    }

    @Test public void bitrateBoundsMalformedRepliesAndLegacyFallback()throws Exception{
        RemoteVideoSettings state=new RemoteVideoSettings(1);state.setSupported(true,true,true);
        assertEquals(-1,state.begin(new RemoteVideoSettings.Values(1,60,1,-1)));
        assertEquals(-1,state.begin(new RemoteVideoSettings.Values(1,60,1,101)));
        RemoteVideoSettings.Values limit=new RemoteVideoSettings.Values(1,60,1,100);long id=state.begin(limit);
        state.receive(reply(id,true).put("request_id",(double)id));assertTrue(state.pending);
        state.receive(reply(id,true).put("version",4294967297L));assertTrue(state.pending);
        state.receive(reply(id,true).put("accepted","true"));assertTrue(state.pending);
        state.setSupported(false);state.receive(reply(id,true));assertEquals(0,state.applied.bitrateMbps);
        state.setSupported(true,true,false);id=state.begin(limit);
        state.receive(reply(id,true));assertTrue(state.pending);
        state.receive(limit.status(id,true));same(limit,state.applied); // Preserve the saved limit for a newer host.
    }

    @Test public void acknowledgementCommitsAndRejectionRollsBack(){
        RemoteVideoSettings state=new RemoteVideoSettings(1);state.setSupported(true);long id=state.begin(first);assertTrue(state.pending);same(new RemoteVideoSettings.Values(1,30,1),state.applied);
        state.receive(first,id,true);same(first,state.selection);assertFalse(state.pending);assertFalse(state.failed);state.expire(id);assertFalse(state.failed);
        id=state.begin(second);state.receive(second,id,false);same(first,state.selection);assertTrue(state.failed);state.begin(second);assertFalse(state.failed);
    }

    @Test public void timeoutLateReplyAndCapabilityLoss(){
        RemoteVideoSettings state=new RemoteVideoSettings(1);state.setSupported(true);long id=state.begin(first);state.expire(id);assertTrue(state.failed);same(new RemoteVideoSettings.Values(1,30,1),state.selection);
        state.receive(first,id,true);same(first,state.selection);assertFalse(state.failed);
        id=state.begin(second);state.setSupported(false);state.receive(second,id,true);state.expire(id);same(first,state.selection);assertFalse(state.failed);assertFalse(state.pending);
    }

}
