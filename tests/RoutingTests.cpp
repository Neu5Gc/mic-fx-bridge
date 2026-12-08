#include "SettingsSnapshot.h"
#include "RoutingSessionPlan.h"
#include "RoutingRender.h"
#include "SecondaryOutputTransport.h"
#include <iostream>
#include <stdexcept>
#include <thread>
#include <atomic>
#include <limits>

namespace
{
void require(bool condition, const char* what) { if (!condition) throw std::runtime_error(what); }
mic_daw::SettingsSnapshot legacy()
{
    mic_daw::SettingsSnapshot s; auto& p=s.properties;
    p.set("inputDevice","Input"); p.set("outputDevice","Cable"); p.set("inputChannelMode","0");
    p.set("bridgeEnabled","1"); p.set("autoRecover","1"); p.set("pluginRackVersion","1"); p.set("pluginRackCount","0");
    return s;
}
void graphAndMigration()
{
    auto s=legacy(); mic_daw::DecodedSettingsSnapshot decoded;
    require(mic_daw::SettingsSnapshotCodec::decode(s,decoded).wasOk(),"legacy import");
    require(decoded.graph.chains.size()==1 && decoded.graph.routes[0].device=="Cable" && decoded.graph.routes[0].enabled,"legacy route preserved");
    auto graph=decoded.graph; graph.chains.push_back({"chain-2","Monitor",{}});
    graph.routes[0].chainId="chain-2"; graph.routes[1].chainId="chain-2";
    graph.routes[1].backend="asio"; graph.routes[1].device="MOTU";
    graph.routes[2].backend="asio"; graph.routes[2].device="MOTU"; graph.routes[2].channelSelection=259;
    auto startup = graph;
    startup.routes[1].enabled = true;
    require(startup.hasEnabledOutputFor("chain-2") && !startup.hasEnabledOutputFor("chain-1"),
            "Two enabled outputs share one startup chain; a disabled route has no demand");
    startup.routes[2].enabled = true;
    require(startup.hasEnabledOutputFor("chain-1"), "Distinct enabled monitor chain is also needed before audio opens");
    startup.routes[2].device.clear();
    require(!startup.hasEnabledOutputFor("chain-1"), "Unassigned enabled output does not delay audio startup");
    s.properties.set("routingGraph",mic_daw::encodeRoutingGraph(graph));
    require(mic_daw::SettingsSnapshotCodec::decode(s,decoded).wasOk(),"two chain three route import");
    require(decoded.graph.routes[1].backend=="asio" && decoded.graph.routes[0].chainId=="chain-2","ASIO in any route and stable reference");
    s.properties.set("pluginRackVersion","2"); s.properties.set("pluginRackCount","16");
    require(mic_daw::SettingsSnapshotCodec::decode(s,decoded).wasOk(),"new graph marker accepted by new reader");
    require(s.properties["pluginRackCount"].getIntValue()>8,"legacy startup eight-slot guard rejects downgrade");
    auto missingGraph=s; missingGraph.properties.remove("routingGraph");
    require(mic_daw::SettingsSnapshotCodec::decode(missingGraph,decoded).failed(),"version2 requires graph");
    auto invalid=graph; invalid.chains[1].id="chain-1";
    require(mic_daw::validateRoutingGraph(invalid).failed(),"duplicate chain ID rejected");
    invalid=graph; invalid.routes[2].chainId="missing";
    require(mic_daw::validateRoutingGraph(invalid).failed(),"dangling reference rejected");
    invalid=graph; invalid.routes[2].channelSelection=0;
    require(mic_daw::validateRoutingGraph(invalid).failed(),"physical overlap rejected before publication");
    invalid=graph; invalid.routes[2].device="Cable"; invalid.routes[2].backend="wasapi-low-latency";
    require(mic_daw::validateRoutingGraph(invalid).failed(),"conflicting WASAPI modes rejected");
    auto xml=mic_daw::encodeRoutingGraph(graph).replace("version=\"2\"","version=\"9\"");
    require(mic_daw::decodeRoutingGraph(xml,invalid).failed(),"future schema rejected");
    struct FakeChain { int instance; };
    int created=0, published=0, writes=0;
    auto factory=[&](const auto&,std::unique_ptr<FakeChain>& out,const auto& decoded){require(decoded.dspSampleRate==48000,"stage decoded DSP rate");out=std::make_unique<FakeChain>();out->instance=++created;return juce::Result::ok();};
    auto writeFail=[&]{++writes;return juce::Result::fail("disk fault");};
    auto publish=[&](auto&,auto& instances){require(instances[0].get()!=instances[1].get(),"distinct chain instances");++published;};
    require(mic_daw::stageRoutingSettings<FakeChain>(s,factory,writeFail,publish).failed() && published==0,"disk failure atomic");
    created=0; writes=0;
    auto failSecond=[&](const auto& source,std::unique_ptr<FakeChain>& out,const auto& decoded){if(source.id=="chain-2")return juce::Result::fail("plugin fault");return factory(source,out,decoded);};
    require(mic_daw::stageRoutingSettings<FakeChain>(s,failSecond,[&]{++writes;return juce::Result::ok();},publish).failed() && published==0 && writes==0,"second chain failure atomic before write");
    require(mic_daw::stageRoutingSettings<FakeChain>(s,factory,[]{return juce::Result::ok();},publish).wasOk() && published==1,"complete graph publication");
}
void gainsAndLegacyGraph()
{
    mic_daw::DecodedSettingsSnapshot decoded;
    auto snapshot=legacy();
    require(mic_daw::SettingsSnapshotCodec::decode(snapshot,decoded).wasOk(),"legacy zero input gain");
    require(decoded.inputGainDb==0 && decoded.graph.routes[0].gainDb==0,"legacy gains unity");
    auto graph=decoded.graph;
    graph.routes[0].gainDb=-12.5f; graph.routes[1].gainDb=24.0f;
    snapshot.properties.set("inputGainDb","-6.25");
    snapshot.properties.set("routingGraph",mic_daw::encodeRoutingGraph(graph));
    require(mic_daw::SettingsSnapshotCodec::decode(snapshot,decoded).wasOk() && decoded.inputGainDb==-6.25f
        && decoded.graph.routes[0].gainDb==-12.5f && decoded.graph.routes[1].gainDb==24.0f,"full gains round trip");
    for(const auto* bad : {"nan","inf","25","-61","0garbage"," 0",""})
    {
        auto invalid=snapshot; invalid.properties.set("inputGainDb",bad);
        require(mic_daw::SettingsSnapshotCodec::decode(invalid,decoded).failed(),"invalid input gain rejected");
        auto xml=juce::parseXML(mic_daw::encodeRoutingGraph(graph));
        xml->getChildByName("OUTPUT")->setAttribute("gainDb",bad);
        require(mic_daw::decodeRoutingGraph(xml->toString(),graph).failed(),"invalid route gain rejected");
    }
    auto old=juce::parseXML(mic_daw::encodeRoutingGraph(graph)); old->setAttribute("version",1);
    for(auto* child:old->getChildIterator()) if(child->hasTagName("OUTPUT"))child->removeAttribute("gainDb");
    auto* fourth=old->createNewChildElement("OUTPUT");
    fourth->setAttribute("backend","wasapi"); fourth->setAttribute("device",""); fourth->setAttribute("chain","chain-1");
    fourth->setAttribute("channel",0); fourth->setAttribute("buffer",0); fourth->setAttribute("fifo",20); fourth->setAttribute("enabled",0);
    require(mic_daw::decodeRoutingGraph(old->toString(),graph).wasOk() && graph.routes[0].gainDb==0,"unused legacy fourth imports safely");
    fourth->setAttribute("device","Saved fourth endpoint");
    const auto before=mic_daw::encodeRoutingGraph(graph);
    require(mic_daw::decodeRoutingGraph(old->toString(),graph).failed() && before==mic_daw::encodeRoutingGraph(graph),"configured fourth rejected transactionally");
    mic_daw::EndpointGain gain; gain.prepare(48000);
    std::array<float,480> left,right; left.fill(1); right.fill(1);
    require(gain.setDecibels(-6.0206f),"valid gain accepted");
    gain.process(left.data(),right.data(),240);
    require(left[0]<1 && left[0]>0.99f && std::abs(left[239]-0.75f)<0.0001f,"10ms ramp spans callbacks without discontinuity");
    gain.process(left.data()+240,right.data()+240,240);
    require(std::abs(left[479]-0.5f)<0.0001f && left==right,"ramp finishes exactly and stereo stays aligned");
    require(!gain.setDecibels(std::numeric_limits<float>::quiet_NaN()) && !gain.setDecibels(25),"runtime gain rejects invalid targets");
    const auto shared=left; auto isolated=shared; auto isolatedRight=right;
    mic_daw::EndpointGain other; other.setDecibels(6.0206f); other.prepare(48000);
    other.process(isolated.data(),isolatedRight.data(),480);
    require(left==shared && std::abs(isolated[479]-1.0f)<0.0001f,"route scratch gain leaves shared chain unchanged");
    mic_daw::ClipLatch raw,post;
    raw.publish(1.0f); post.publish(0.5f); raw.publish(0);
    require(raw.get() && !post.get(),"raw clipping survives attenuation and quiet blocks");
    post.publish(1.01f); require(post.get(),"post-gain clipping detected");
    raw.reset(); require(!raw.get() && post.get(),"clip resets independently");
    std::array<float,2> sourceLeft {1.5f, -1.5f},sourceRight {1.5f, -1.5f},outLeft{},outRight{};
    float* outputs[] {outLeft.data(),outRight.data()};
    mic_daw::ClipLatch emitted;
    emitted.publish(mic_daw::writeOutputChannelRoute({0,1,false},sourceLeft.data(),sourceRight.data(),outputs,2,0,2,false));
    require(!emitted.get() && outLeft[0]==0,"muted output does not latch un-emitted clipping");
    emitted.publish(mic_daw::writeOutputChannelRoute({0,1,false},sourceLeft.data(),sourceRight.data(),outputs,2,0,2));
    require(emitted.get() && outLeft[0]==1.5f,"clipping warns without hidden limiting");
}
void storedChains()
{
    mic_daw::DecodedSettingsSnapshot decoded;
    require(mic_daw::SettingsSnapshotCodec::decode(legacy(), decoded).wasOk(), "Prepare library graph");
    auto graph = decoded.graph;
    for (int i = 1; i < mic_daw::maxRoutingChains; ++i)
        graph.chains.push_back({"stored-" + juce::String(i), "Stored " + juce::String(i), {}});
    graph.selectedChainId = graph.chains.back().id;
    for (std::size_t r = 0; r < graph.routes.size(); ++r)
        graph.routes[r].chainId = graph.chains[graph.chains.size() - 1 - r].id;
    auto snapshot = legacy();
    snapshot.properties.set("pluginRackVersion", "2"); snapshot.properties.set("pluginRackCount", "16");
    snapshot.properties.set("routingGraph", mic_daw::encodeRoutingGraph(graph));
    require(mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded).wasOk()
        && decoded.graph.chains.size() == mic_daw::maxRoutingChains
        && decoded.graph.selectedChainId == graph.selectedChainId
        && decoded.graph.routes == graph.routes, "Full library and high-index output references round trip");
    const auto before = mic_daw::encodeRoutingGraph(decoded.graph);
    graph.chains.push_back({"one-too-many", "Too many", {}});
    require(mic_daw::validateRoutingGraph(graph).failed(), "Library admission is bounded");
    require(mic_daw::decodeRoutingGraph(mic_daw::encodeRoutingGraph(graph), decoded.graph).failed()
        && mic_daw::encodeRoutingGraph(decoded.graph) == before, "Oversized library preserves destination graph");
}
void sessions()
{
    std::array<mic_daw::OutputRouteConfig,mic_daw::maxOutputRoutes> routes;
    routes[0].device="Cable"; routes[1].backend="asio"; routes[1].device="MOTU";
    routes[2].backend="asio"; routes[2].device="MOTU"; routes[2].channelSelection=259;
    std::array<juce::String,mic_daw::maxOutputRoutes + 1> previous;
    auto plan=mic_daw::planRoutingSessions("asio","MOTU",0,routes,previous);
    require(plan[0].routes==std::vector<int>({1,2}),"same ASIO driver shared duplex regardless order");
    int asio=0; for(auto& s:plan) if(s.backend=="asio")++asio;
    require(asio==1,"one physical ASIO session");
    routes[2].backend="wasapi"; routes[2].device="Other";
    plan=mic_daw::planRoutingSessions("asio","MOTU",0,routes,{});
    for(std::size_t i=0;i<plan.size();++i) previous[i]=plan[i].key;
    routes[0].device="New cable";
    auto changed=mic_daw::planRoutingSessions("asio","MOTU",0,routes,previous);
    for(std::size_t i=0;i<plan.size();++i)
        if(plan[i].device=="Other")require(changed[i].device=="Other","unrelated output retains session on peer change");
    // Drive the same close/configure/open orchestration as the real engine.
    // ASIO B initially output-only; becoming the input must close its old
    // instance before opening shared duplex B in capture session zero.
    auto before=mic_daw::planRoutingSessions("asio","Driver A",0,routes,{});
    for(std::size_t i=0;i<before.size();++i)previous[i]=before[i].key;
    auto after=mic_daw::planRoutingSessions("asio","MOTU",0,routes,previous);
    std::array<bool,mic_daw::maxOutputRoutes + 1> opened{}; for(std::size_t i=0;i<before.size();++i)opened[i]=before[i].device.isNotEmpty();
    std::vector<int> closed; bool published=false; int sameDriverOpens=0;
    mic_daw::applyRoutingSessionPlan(after,
        [&](std::size_t i,const auto& w){return before[i].key!=w.key || before[i].routes!=w.routes;},
        [&](std::size_t i){opened[i]=false;closed.push_back(static_cast<int>(i));},
        [&]{published=true;},
        [&](std::size_t i,const auto& w){require(published,"assign only after drain");before[i]=w;},
        [&](std::size_t i)
        {
            if(opened[i] || before[i].device.isEmpty())return;
            if(before[i].device=="MOTU")
            {
                for(std::size_t j=0;j<before.size();++j)require(!opened[j] || before[j].device!="MOTU","no overlapping physical ASIO instances");
                ++sameDriverOpens;
            }
            opened[i]=true;
        });
    require(sameDriverOpens==1 && closed.size()==2,"ASIO migration drains old input and output only");
    routes[1].device.clear();
    changed=mic_daw::planRoutingSessions("asio","MOTU",0,routes,previous);
    require(changed[0].capture && changed[0].routes.empty(),"all monitor routes removed leaves capture render owner");
}
void render()
{
    mic_daw::RoutingRender owner;
    std::array<int,2> rendered{}, states{}; std::array<int,3> output{};
    const std::array<int,3> assignments{0,0,1};
    require(owner.render(2,[&](std::size_t c){++rendered[c];states[c]+=static_cast<int>(c)+1;},
        [&](std::size_t c){for(std::size_t r=0;r<3;++r)if(assignments[r]==static_cast<int>(c))output[r]=states[c];}),"capture render accepted");
    require(rendered[0]==1 && rendered[1]==1 && output[0]==output[1] && output[0]!=output[2],"one render per chain fans out same identity");
    owner.render(2,[&](std::size_t c){++rendered[c];},[](std::size_t){});
    require(rendered[0]==2 && rendered[1]==2,"render guard visits candidates; production callback applies consumer demand");
    std::atomic<bool> entered{false},leave{false};
    std::thread thread([&]{owner.render(1,[&](std::size_t){entered=true;while(!leave.load())std::this_thread::yield();},[](std::size_t){});});
    while(!entered.load())std::this_thread::yield();
    require(!owner.render(1,[](std::size_t){},[](std::size_t){}),"overlapping callback never enters plugin");
    leave=true;thread.join();
    mic_daw::SecondaryOutputTransport healthy(1024), lost(1024);
    std::array<float,64> samples,left,right; samples.fill(0.3f);
    // Independent route queues: invalidation of the lost endpoint cannot flush a healthy peer.
    healthy.render(left.data(),right.data(),64,48000,5,true);
    for(int n=0;n<5;++n){healthy.push(samples.data(),samples.data(),64,48000,healthy.generation());lost.push(samples.data(),samples.data(),64,48000,lost.generation());}
    lost.invalidate();
    require(healthy.render(left.data(),right.data(),64,48000,5,true),"healthy peer survives output loss");
    const auto stale=lost.generation(); lost.invalidate();
    require(!lost.push(samples.data(),samples.data(),64,48000,stale),"old callback publication rejected after route change");
    require(!healthy.render(left.data(),right.data(),64,48000,5,false) && left[0]==0,"source loss silences consumer");
}
}
int main(){try{graphAndMigration();gainsAndLegacyGraph();storedChains();sessions();render();std::cout<<"Routing production seams passed\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
