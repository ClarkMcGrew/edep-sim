//
// Implementation for concrete G4PersistencyManager.
//

#include <TPRegexp.h>

#include "EDepSimPersistencyManager.hh"
#include "EDepSimPersistencyMessenger.hh"
#include "EDepSimVertexInfo.hh"
#include "EDepSimTrajectory.hh"
#include "EDepSimTrajectoryPoint.hh"
#include "EDepSimTrajectoryMap.hh"
#include "EDepSimHitSegment.hh"
#include "EDepSimHitSurface.hh"
#include "EDepSimException.hh"
#include "EDepSimUserRunAction.hh"
#include "EDepSimLog.hh"

#include <G4ios.hh>
#include <G4RunManager.hh>
#include <G4Event.hh>
#include <G4Run.hh>
#include <G4PrimaryVertex.hh>
#include <G4PrimaryParticle.hh>
#include <G4StepStatus.hh>
#include <G4ProcessType.hh>
#include <G4EmProcessSubType.hh>
#include <G4UnitsTable.hh>
#include <G4ParticleTable.hh>
#include <G4SDManager.hh>
#include <G4HCtable.hh>
#include <G4AttDef.hh>
#include <G4AttValue.hh>

#include <G4SystemOfUnits.hh>
#include <G4PhysicalConstants.hh>

#include <memory>
#include <typeinfo>

// Handle foraging the edep-sim information into convenience classes that are
// independent of geant4 and edep-sim internal dependencies.  The classes are
// suitable for saving directly to root (and will be by default if this class
// isn't inherited).  This class can be inherited, and the convenience objects
// can be accessed using specific getters.  If this class is used directly,
// then it will create a simple tree that can be analyzed using root.  The
// best way to access the tree is with the root interface to python (no
// headers needed), or by using ROOT TFile::MakeProject.
EDepSim::PersistencyManager::PersistencyManager():
    G4VPersistencyManager(), fFilename("/dev/null"),
    fLengthThreshold(10*mm),
    fGammaThreshold(5*MeV), fNeutronThreshold(50*MeV),
    fTrajectoryPointAccuracy(1.*mm), fTrajectoryPointDeposit(0*MeV),
    fSaveAllPrimaryTrajectories(true),
    fSaveAllTrajectories(std::nan("not-set")) {
    fPersistencyMessenger = new EDepSim::PersistencyMessenger(this);
}

// This is called by the G4RunManager during AnalyzeEvent.
EDepSim::PersistencyManager::~PersistencyManager() {
    ClearTrajectoryBoundaries();
    delete fPersistencyMessenger;
}

G4bool EDepSim::PersistencyManager::Open(G4String filename) {
    EDepSimSevere(" -- Open is not implimented for " << filename);
    SetFilename(filename);
    return false;
}

/// Make sure the output file is closed.
G4bool EDepSim::PersistencyManager::Close(void) {
    EDepSimSevere(" -- Close is not implimented.");
    return false;
}

// This is called by the G4RunManager during AnalyzeEvent.
G4bool EDepSim::PersistencyManager::Store(const G4Event* anEvent) {
    UpdateSummaries(anEvent);
    return false;
}

// This is called by the G4RunManager during AnalyzeEvent.
G4bool EDepSim::PersistencyManager::Store(const G4Run* aRun) {
    if (!aRun) return false;
    EDepSimSevere(" -- Run store called without a save method for "
                  << "GEANT4 run " << aRun->GetRunID());
    return false;
}

// This is called by the G4RunManager during AnalyzeEvent.
G4bool EDepSim::PersistencyManager::Store(const G4VPhysicalVolume* aWorld) {
    if (!aWorld) return false;
    EDepSimSevere(" -- Geometry store called without a save method for "
                  << aWorld->GetName());
    return false;
}

void EDepSim::PersistencyManager::AddTrajectoryBoundary(const G4String& b) {
    TPRegexp* bound = new TPRegexp(b.c_str());
    fTrajectoryBoundaries.push_back(bound);
}

void EDepSim::PersistencyManager::ClearTrajectoryBoundaries() {
    for (std::vector<TPRegexp*>::iterator r = fTrajectoryBoundaries.begin();
         r != fTrajectoryBoundaries.end();
         ++r) {
        delete (*r);
    }
    fTrajectoryBoundaries.clear();
}

void EDepSim::PersistencyManager::AddTrajectoryRule(int process,
                                                    int subprocess,
                                                    double threshold,
                                                    int category) {
    if (category == 0) {
        EDepSimError("Trajectory rule applies to nothing... skipped");
        return;
    }
    fTrajectoryRules.emplace_back(
        TrajectoryRule(process,subprocess,threshold,category));
}

bool EDepSim::PersistencyManager::MatchesTrajectoryRule(int process,
                                                        int subprocess,
                                                        double enr,
                                                        int category) {
    for (const TrajectoryRule& rule : fTrajectoryRules) {
        if (enr < rule.fThreshold) {
            continue;
        }
        if (rule.fProcess >= 0 and process != rule.fProcess) {
            continue;
        }
        if (rule.fSubprocess >= 0 and subprocess != rule.fSubprocess) {
            continue;
        }
        if (rule.fCategory >= 0 and (category & rule.fCategory) == 0) {
            continue;
        }
        return true;
    }
    return false;
}

bool EDepSim::PersistencyManager::SaveTrajectoryBoundary(G4VTrajectory* g4Traj,
                                                         G4StepStatus status,
                                                         G4String currentVolume,
                                                         G4String prevVolume) {
    if (status != fGeomBoundary) return false;
    std::string particleInfo = ":" + g4Traj->GetParticleName();
    if (std::abs(g4Traj->GetCharge())<0.1) particleInfo += ":neutral";
    else particleInfo += ":charged";
    std::string current = particleInfo + ":" + currentVolume;
    std::string previous = particleInfo + ":" + prevVolume;
    for (std::vector<TPRegexp*>::iterator r = fTrajectoryBoundaries.begin();
         r != fTrajectoryBoundaries.end();
         ++r) {
        // Check if a watched volume is being entered.
        if ((*r)->Match(current)>0 && (*r)->Match(previous)<1) {
            EDepSimNamedDebug("boundary","Entering " << current);
            return true;
        }
        // Check if a watched volume is being exited.
        if ((*r)->Match(current)<1 && (*r)->Match(previous)>0) {
            EDepSimNamedDebug("boundary","Exiting " << current);
            return true;
        }
    }
    return false;
}

void EDepSim::PersistencyManager::UpdateSummaries(const G4Event* event) {

    const G4Run* runInfo = G4RunManager::GetRunManager()->GetCurrentRun();

    fEventSummary.RunId = runInfo->GetRunID();
    fEventSummary.EventId = event->GetEventID();
    EDepSimLog("Event Summary for run " << fEventSummary.RunId
               << " event " << fEventSummary.EventId);

    // Summarize the trajectories first. This goes through the
    // EDepSim::TrajectoryContainer and marks the trajectory objects that
    // should be saved.
    MarkTrajectories(event);

    SummarizePrimaries(fEventSummary.Primaries,event->GetPrimaryVertex());
    EDepSimLog("   Primaries " << fEventSummary.Primaries.size());

    SummarizeTrajectories(fEventSummary.Trajectories,
                          fEventSummary.Primaries,
                          event);
    EDepSimLog("   Trajectories " << fEventSummary.Trajectories.size());

    SummarizePhotonDetectors(fEventSummary.PhotonDetectors, event);
    EDepSimLog("   Photon Detectors "
               << fEventSummary.PhotonDetectors.size());

    SummarizeSegmentDetectors(fEventSummary.SegmentDetectors, event);
    EDepSimLog("   Segment Detectors "
               << fEventSummary.SegmentDetectors.size());
}

void EDepSim::PersistencyManager::SummarizePrimaries(
    TG4PrimaryVertexContainer& dest,
    const G4PrimaryVertex* src) {
    dest.clear();

    if (!src) return;

    while (src) {
        TG4PrimaryVertex vtx;

        vtx.Position.SetX(src->GetX0());
        vtx.Position.SetY(src->GetY0());
        vtx.Position.SetZ(src->GetZ0());
        vtx.Position.SetT(src->GetT0());

        // Add the particles associated with the vertex to the summary.
        for (int i=0; i< src->GetNumberOfParticle(); ++i) {
            TG4PrimaryParticle prim;
            G4PrimaryParticle *g4Prim = src->GetPrimary(i);
            double E = 0.0;
            if (g4Prim->GetG4code()) {
                prim.Name = g4Prim->GetG4code()->GetParticleName();
                E = pow(g4Prim->GetG4code()->GetPDGMass(),2);
            }
            else {
                prim.Name = "unknown";
            }
            prim.PDGCode = g4Prim->GetPDGcode();
            prim.TrackId = g4Prim->GetTrackID() - 1;
            prim.Momentum.SetX(g4Prim->GetPx());
            prim.Momentum.SetY(g4Prim->GetPy());
            prim.Momentum.SetZ(g4Prim->GetPz());
            E += pow(prim.Momentum.P(),2);
            if (E>0) E = std::sqrt(E);
            else E = 0;
            prim.Momentum.SetE(E);
            vtx.Particles.push_back(prim);
        }

        // Check to see if there is any user information associated with the
        // vertex.
        EDepSim::VertexInfo* srcInfo
            = dynamic_cast<EDepSim::VertexInfo*>(src->GetUserInformation());
        if (srcInfo) {
            vtx.GeneratorName = srcInfo->GetName();
            vtx.Reaction = srcInfo->GetReaction();
            vtx.Filename = srcInfo->GetFilename();
            vtx.InteractionNumber = srcInfo->GetInteractionNumber();
            vtx.CrossSection = srcInfo->GetCrossSection();
            vtx.DiffCrossSection = srcInfo->GetDiffCrossSection();
            vtx.Weight = srcInfo->GetWeight();
            vtx.Probability = srcInfo->GetProbability();

            const G4PrimaryVertex* infoVertex
                = srcInfo->GetInformationalVertex();
            if (infoVertex) {
                SummarizePrimaries(vtx.Informational,
                                   srcInfo->GetInformationalVertex());
            }
        }

        dest.push_back(vtx);
        src = src->GetNext();
    }
}

void EDepSim::PersistencyManager::SummarizeTrajectories(
    TG4TrajectoryContainer& dest,
    TG4PrimaryVertexContainer& primDest,
    const G4Event* event) {
    dest.clear();

    // The trajectories that should be saved must have already been marked
    // using MarkTrajectories()

    // Build a map of the original G4 TrackID to the new relocated TrackId
    // (note capitalization).  This also uses the fact that maps are sorted as
    // a hack to prevent writing a predicate to sort TG4Trajectories (because
    // I'm lazy).
    fTrackIdMap.clear();

    const G4TrajectoryContainer* trajectories = event->GetTrajectoryContainer();
    if (!trajectories) {
        EDepSimError("No trajectory container");
        return;
    }
    if (!trajectories->GetVector()) {
        EDepSimError("No trajectory vector in trajectory container");
        return;
    }

    int index = 0;
    TG4TrajectoryContainer tempContainer;
    for (TrajectoryVector::iterator t = trajectories->GetVector()->begin();
         t != trajectories->GetVector()->end();
         ++t) {
        EDepSim::Trajectory* ndTraj = dynamic_cast<EDepSim::Trajectory*>(*t);
        if (ndTraj == nullptr) {
            EDepSimError("Trajectory MUST be an EDepSim::Trajectory");
            throw;
        }

        // Check if the trajectory should be saved.
        if (!ndTraj->SaveTrajectory()) {
            EDepSimTrace("Skip " << ndTraj->GetTrackID());
            continue;
        }

        // Set the particle type information.
        G4ParticleDefinition* part
            = G4ParticleTable::GetParticleTable()->FindParticle(
                ndTraj->GetParticleName());
        if (!part) {
            EDepSimError(std::string("EDepSim::RootPersistencyManager::")
                         + "No particle information for "
                         + ndTraj->GetParticleName());
        }

        fTrackIdMap[ndTraj->GetTrackID()] = index++;

        TG4Trajectory traj;
        traj.TrackId = ndTraj->GetTrackID();
        traj.Name = ndTraj->GetParticleName();
        traj.PDGCode = ndTraj->GetPDGEncoding();
        traj.ParentId = ndTraj->GetParentID();
        traj.InitialMomentum.SetXYZM(ndTraj->GetInitialMomentum().x(),
                                     ndTraj->GetInitialMomentum().y(),
                                     ndTraj->GetInitialMomentum().z(),
                                     part->GetPDGMass());
        CopyTrajectoryPoints(traj,ndTraj);
        int throttle = 999999;
        do {
            if (traj.ParentId == 0) break;
            EDepSim::Trajectory* pTraj
                = dynamic_cast<EDepSim::Trajectory*>(
                    EDepSim::TrajectoryMap::Get(traj.ParentId,event));
            if (!pTraj) {
                EDepSimError("Trajectory " << traj.ParentId
                             << " does not exist");
                throw;
            }
            if (pTraj->SaveTrajectory()) break;
            traj.ParentId = pTraj->GetParentID();
        } while (--throttle > 0);
        tempContainer.push_back(traj);
    }

    // Reorder the trajectories using the sorted fTrackIdMap.  This uses the
    // fact that the map is going to have the right sort order.
    for (TrackIdMap::iterator i = fTrackIdMap.begin();
         i != fTrackIdMap.end(); ++i) {
        dest.push_back(tempContainer[i->second]);
    }

    // Now that the trajectories are reordered, reassign the mapping from the
    // original ndTraj->GetTrackID() value to the index in the Trajectories
    // vector.
    index = 0;
    for (TrackIdMap::iterator i = fTrackIdMap.begin();
         i != fTrackIdMap.end(); ++i) {
        i->second = index++;
    }

    // Make double sure that TrackID zero maps to the non-existent -1.
    fTrackIdMap[0] = -1;

    // Rewrite the track ids so that they are consecutive.
    for (TG4TrajectoryContainer::iterator
             t = dest.begin();
         t != dest.end(); ++t) {
        TrackIdMap::iterator id = fTrackIdMap.find(t->TrackId);
        if (id == fTrackIdMap.end()) EDepSimThrow("Bad track id");
        t->TrackId = id->second;
        id = fTrackIdMap.find(t->ParentId);
        if (id == fTrackIdMap.end()) EDepSimThrow("Bad track id");
        t->ParentId = id->second;
    }

    // Refill the primary particle trajectory ids.  If the Track Id isn't in
    // the fTrackId map the primary particle does not have a saved trajectory.
    for (TG4PrimaryVertex& vtx : primDest) {
        for (TG4PrimaryParticle& part : vtx.Particles) {
            // GetTrackId() returns the index of the particle in the stack,
            // but TrackIdMap uses the internal track number (which counts
            // from one).
            TrackIdMap::iterator id  = fTrackIdMap.find(part.GetTrackId()+1);
            if (id == fTrackIdMap.end()) part.TrajId = -1;
            else part.TrajId = id->second;
        }
    }

}

void EDepSim::PersistencyManager::MarkTrajectories(const G4Event* event) {
    const G4TrajectoryContainer* trajectories = event->GetTrajectoryContainer();
    if (!trajectories) {
        EDepSimVerbose("No Trajectories ");
        return;
    }

    // Go through all of the trajectories and save:
    //
    //   ** Trajectories from primary particles if
    //       1) a daughter deposited energy in a sensitive detector
    //       2) or, SaveAllPrimaryTrajectories() is true
    //
    //   ** Trajectories that the user has explicitly requested by
    //         setting a /edep/db/set/trajectoryRule
    //
    //   ** Trajectories created by a particle decay if
    //       1) a daughter deposited energy in a sensitve detector
    //       2) or, SaveAllPrimaryTrajectories() is true.
    //
    //   ** Charged particle trajectories that pass through a sensitive
    //         detector.
    //
    //   ** Gamma-rays and neutrons above a threshold which have daughters
    //         depositing energy in a sensitive detector.
    //
    for (TrajectoryVector::iterator t = trajectories->GetVector()->begin();
         t != trajectories->GetVector()->end();
         ++t) {
        EDepSim::Trajectory* ndTraj = dynamic_cast<EDepSim::Trajectory*>(*t);
        if (ndTraj == nullptr) {
            EDepSimError("Trajectory MUST be an EDepSim::Trajectory");
            throw;
        }
        std::string particleName = ndTraj->GetParticleName();
        std::string processName = ndTraj->GetProcessName();
        int processType = ndTraj->GetProcessType();
        int processSubtype = ndTraj->GetProcessSubType();
        double initialMomentum = ndTraj->GetInitialMomentum().mag();

        // Check if all primary particle trajectories should be saved.  The
        // primary particle should always be saved if it, or any of it's
        // children, deposited energy in a sensitive detector.  If the primary
        // didn't deposit energy in a sensitive detector, then it will only be
        // saved if SaveAllPrimaryTrajectories is true.
        if (ndTraj->GetParentID() == 0) {
            if (ndTraj->GetSDTotalEnergyDeposit()>1*eV
                || GetSaveAllPrimaryTrajectories()) {
                ndTraj->MarkTrajectory();
                continue;
            }
        }

        // Check if the user as explicitly asked for this trajectory by
        // setting a value for the /edep/db/set/trajectoryRule macro command.
        // The argument "1" flags that this is checking for a trajectory, and
        // not a trajectory point.
        if (MatchesTrajectoryRule(processType, processSubtype,
                                  initialMomentum, 1)) {
            // Save this trajectory, and it's immediate parent.
            ndTraj->MarkTrajectory(1);
            continue;
        }

        // Check if everything should be saved.
        if (std::isfinite(GetSaveAllTrajectories())) {
            if (initialMomentum > GetSaveAllTrajectories()) {
                ndTraj->MarkTrajectory();
                continue;
            }
        }

        // Don't save the neutrinos
        if (particleName == "anti_nu_e") continue;
        if (particleName == "anti_nu_mu") continue;
        if (particleName == "anti_nu_tau") continue;
        if (particleName == "nu_e") continue;
        if (particleName == "nu_mu") continue;
        if (particleName == "nu_tau") continue;

        // Save any decay product if it caused any energy deposit at all, or
        // all decay products if all primaries are suppose to be saved.
        if (processName == "Decay") {
            if (ndTraj->GetSDTotalEnergyDeposit()>1*eV
                || GetSaveAllPrimaryTrajectories()) {
                // Make sure the parent is also saved.
                ndTraj->MarkTrajectory(1);
                continue;
            }
        }

        // Save particles that produce charged track inside a sensitive
        // detector.  This doesn't automatically save the parents, but the
        // parents will be automatically considered for saving by the next bit
        // of code.
        if (ndTraj->GetSDLength() > GetLengthThreshold()) {
            ndTraj->MarkTrajectory(0);
            continue;
        }

        // For the next part, only consider particles where the children have
        // deposited energy in a sensitive detector.
        if (ndTraj->GetSDTotalEnergyDeposit()<1*eV) {
            continue;
        }

        // Save higher energy gamma rays that have descendents depositing
        // energy in a sensitive detector.  This only affects secondary
        // photons since primary photons are handled above.
        if (particleName == "gamma" && initialMomentum > GetGammaThreshold()) {
            ndTraj->MarkTrajectory(0);
            continue;
        }

        // Save higher energy neutrons that have descendents depositing energy
        // in a sensitive detector.  This only affects secondary neutrons
        // since primary neutrons are controlled above.
        if (particleName == "neutron"
            && (initialMomentum > GetNeutronThreshold()
                || ndTraj->GetSDTotalEnergyDeposit() > GetNeutronThreshold())) {
            ndTraj->MarkTrajectory(0);
            continue;
        }
    }

    // Go through all of the event hit collections and make sure that all
    // primary trajectories and trajectories contributing to a hit are saved.
    // These are mostly a sub-set of the trajectories marked in the previous
    // step, but there are a few corner cases, like short tracks, where
    // trajectories are not saved because of thesholds.  Everything that makes
    // a hit is saved.
    G4HCofThisEvent* hitCollections = event->GetHCofThisEvent();
    if (!hitCollections) return;
    for (int i=0; i < hitCollections->GetNumberOfCollections(); ++i) {
        G4VHitsCollection* g4Hits = hitCollections->GetHC(i);
        if (g4Hits->GetSize()<1) continue;
        for (unsigned int h=0; h<g4Hits->GetSize(); ++h) {

            // Explicitly save the primaries.  It will probably be marked
            // again with the contributors, but that's OK.  This catches some
            // corner cases where the primary isn't what you would expect.
            // This will mark decay products as primaries, and then the
            // primary for the decay product too.
            int primaryId = 0;

            // Get the primary id if this is a HitSegment.
            EDepSim::HitSegment* g4HitSeg
                = dynamic_cast<EDepSim::HitSegment*>(g4Hits->GetHit(h));
            if (g4HitSeg) primaryId = g4HitSeg->GetPrimaryTrajectoryId();

            // Get the primary id if this is a HitSurface
            EDepSim::HitSurface* g4HitSurf
                = dynamic_cast<EDepSim::HitSurface*>(g4Hits->GetHit(h));
            if (g4HitSurf) {
                primaryId = g4HitSurf->GetPrimaryTrajectoryId();
            }

            while (primaryId > 0) {
                EDepSim::Trajectory* ndTraj
                    = dynamic_cast<EDepSim::Trajectory*>(
                        EDepSim::TrajectoryMap::Get(primaryId,event));
                if (ndTraj) {
                    ndTraj->MarkTrajectory(0);
                }
                else {
                    EDepSimWarn("Primary trajectory not found");
                    break;
                }
                int parentId = ndTraj->GetParentID();
                if (parentId <= 0) break;
                primaryId
                    = EDepSim::TrajectoryMap::FindPrimaryId(parentId,event);
            }

            // Make sure that all the contributors associated with this hit
            // are saved.
            if (g4HitSeg == nullptr) continue;
            for (int j = 0; j < g4HitSeg->GetContributorCount(); ++j) {
                int contribId = g4HitSeg->GetContributor(j);
                EDepSim::Trajectory* contribTraj
                    = dynamic_cast<EDepSim::Trajectory*>(
                        EDepSim::TrajectoryMap::Get(contribId,event));
                if (contribTraj) {
                    contribTraj->MarkTrajectory(0);
                }
                else {
                    EDepSimError("Contributor trajectory not found");
                }
            }
        }
    }
}

void EDepSim::PersistencyManager::CopyTrajectoryPoints(TG4Trajectory& traj,
                                                       G4VTrajectory* g4Traj) {
    std::vector<int> selected;

    // Choose the trajectory points that are going to be saved.
    SelectTrajectoryPoints(selected, g4Traj);

    // Make sure the selected trajectory points are in order and unique.
    std::sort(selected.begin(),selected.end());
    selected.erase(std::unique(selected.begin(), selected.end()),
                   selected.end());

    ////////////////////////////////////
    // Save the trajectories.
    ////////////////////////////////////
    for (std::vector<int>::iterator tp = selected.begin();
         tp != selected.end(); ++tp) {
        EDepSim::TrajectoryPoint* edepPoint
            = dynamic_cast<EDepSim::TrajectoryPoint*>(g4Traj->GetPoint(*tp));
        TG4TrajectoryPoint point;
        point.Position.SetXYZT(edepPoint->GetPosition().x(),
                               edepPoint->GetPosition().y(),
                               edepPoint->GetPosition().z(),
                               edepPoint->GetTime());
        point.Momentum.SetXYZ(edepPoint->GetMomentum().x(),
                              edepPoint->GetMomentum().y(),
                              edepPoint->GetMomentum().z());
        point.Process = edepPoint->GetProcessType();
        point.Subprocess = edepPoint->GetProcessSubType();
        traj.Points.push_back(point);
    }
}

void
EDepSim::PersistencyManager::SummarizePhotonDetectors(
    TG4PhotonHitDetectors& dest,
    const G4Event* event) {
    dest.clear();

    G4HCofThisEvent* HCofEvent = event->GetHCofThisEvent();
    if (!HCofEvent) return;
    G4SDManager *sdM = G4SDManager::GetSDMpointer();
    G4HCtable *hcT = sdM->GetHCtable();
    // Copy each of the hit categories into the output event.
    for (int i=0; i<hcT->entries(); ++i) {
        G4String SDname = hcT->GetSDname(i);
        G4String HCname = hcT->GetHCname(i);
        int HCId = sdM->GetCollectionID(SDname+"/"+HCname);
        G4VHitsCollection* g4Hits = HCofEvent->GetHC(HCId);
        if (!g4Hits || g4Hits->GetSize()<1) continue;
        EDepSim::HitSurface* hitSurf
            = dynamic_cast<EDepSim::HitSurface*>(g4Hits->GetHit(0));
        if (!hitSurf) continue;
        SummarizePhotonHits(dest[SDname],g4Hits);
    }
}

void
EDepSim::PersistencyManager::SummarizePhotonHits(TG4PhotonHitContainer& dest,
                                                 G4VHitsCollection* g4Hits) {
    dest.clear();

    EDepSim::HitSurface* g4HitSurf
        = dynamic_cast<EDepSim::HitSurface*>(g4Hits->GetHit(0));
    if (!g4HitSurf) return;

    int photonHits = 0;
    for (std::size_t h=0; h<g4Hits->GetSize(); ++h) {
        g4HitSurf = dynamic_cast<EDepSim::HitSurface*>(g4Hits->GetHit(h));
        int primaryId = -1;
        TrackIdMap::iterator t
            = fTrackIdMap.find(g4HitSurf->GetPrimaryTrajectoryId());
        if (t != fTrackIdMap.end()) {
            primaryId = t->second;
        }

        ++photonHits;
        TG4PhotonHit hit;
        hit.PrimaryId = primaryId;
        hit.Process = g4HitSurf->GetProcessSubtype();
        hit.EnergyDeposit = g4HitSurf->GetEnergyDeposit();
        hit.Start.SetXYZT(g4HitSurf->GetStart().x(),
                          g4HitSurf->GetStart().y(),
                          g4HitSurf->GetStart().z(),
                          g4HitSurf->GetStart().t());
        hit.Stop.SetXYZT(g4HitSurf->GetPosition().x(),
                         g4HitSurf->GetPosition().y(),
                         g4HitSurf->GetPosition().z(),
                         g4HitSurf->GetPosition().t());
        dest.push_back(hit);
    }
}

void
EDepSim::PersistencyManager::SummarizeSegmentDetectors(
    TG4HitSegmentDetectors& dest,
    const G4Event* event) {
    dest.clear();

    G4HCofThisEvent* HCofEvent = event->GetHCofThisEvent();
    if (!HCofEvent) return;
    G4SDManager *sdM = G4SDManager::GetSDMpointer();
    G4HCtable *hcT = sdM->GetHCtable();
    // Copy each of the hit categories into the output event.
    for (int i=0; i<hcT->entries(); ++i) {
        G4String SDname = hcT->GetSDname(i);
        G4String HCname = hcT->GetHCname(i);
        int HCId = sdM->GetCollectionID(SDname+"/"+HCname);
        G4VHitsCollection* g4Hits = HCofEvent->GetHC(HCId);
        if (!g4Hits || g4Hits->GetSize()<1) continue;
        EDepSim::HitSegment* hitSeg
            = dynamic_cast<EDepSim::HitSegment*>(g4Hits->GetHit(0));
        if (!hitSeg) continue;
        SummarizeHitSegments(event, dest[SDname],g4Hits);
    }
}

void
EDepSim::PersistencyManager::SummarizeHitSegments(const G4Event* event,
                                                  TG4HitSegmentContainer& dest,
                                                  G4VHitsCollection* g4Hits) {
    dest.clear();

    EDepSim::HitSegment* g4HitSeg
        = dynamic_cast<EDepSim::HitSegment*>(g4Hits->GetHit(0));
    if (!g4HitSeg) return;

    for (std::size_t h=0; h<g4Hits->GetSize(); ++h) {
        g4HitSeg = dynamic_cast<EDepSim::HitSegment*>(g4Hits->GetHit(h));
        TG4HitSegment hit;
        TrackIdMap::iterator t
            = fTrackIdMap.find(g4HitSeg->GetPrimaryTrajectoryId());
        if (t == fTrackIdMap.end()) {
            EDepSimThrow("Invalid primary id");
        }
        hit.PrimaryId = t->second;
        hit.EnergyDeposit = g4HitSeg->GetEnergyDeposit();
        hit.SecondaryDeposit = g4HitSeg->GetSecondaryDeposit();
        hit.TrackLength = g4HitSeg->GetTrackLength();
        CopyHitContributors(event,hit.Contrib,g4HitSeg->GetContributors());
        hit.Start.SetXYZT(g4HitSeg->GetStart().x(),
                          g4HitSeg->GetStart().y(),
                          g4HitSeg->GetStart().z(),
                          g4HitSeg->GetStart().t());
        hit.Stop.SetXYZT(g4HitSeg->GetStop().x(),
                         g4HitSeg->GetStop().y(),
                         g4HitSeg->GetStop().z(),
                         g4HitSeg->GetStop().t());
        dest.push_back(hit);
    }
}

void EDepSim::PersistencyManager::CopyHitContributors(
    const G4Event* event,
    std::vector<int>& dest,
    const std::vector<int>& src) {

    dest.clear();

    for (std::vector<int>::const_iterator c = src.begin();
         c != src.end(); ++c) {
        // Check each contributor to make sure that it is a valid
        // trajectory.  If it isn't in the trajectory map, then set it
        // to a parent that is.
        EDepSim::Trajectory* ndTraj
            = dynamic_cast<EDepSim::Trajectory*>(
                EDepSim::TrajectoryMap::Get(*c,event));
        while (ndTraj && !ndTraj->SaveTrajectory()) {
            ndTraj = dynamic_cast<EDepSim::Trajectory*>(
                EDepSim::TrajectoryMap::Get(ndTraj->GetParentID(),event));
        }
        if (!ndTraj) {
            dest.push_back(-1);
            continue;
        }
        TrackIdMap::iterator t = fTrackIdMap.find(ndTraj->GetTrackID());
        if (t == fTrackIdMap.end()) {
            EDepSimThrow("Contributor with unknown trajectory: "
                         << ndTraj->GetTrackID());
        }
        dest.push_back(t->second);
    }

    // Remove the duplicate entries.
    std::sort(dest.begin(),dest.end());
    dest.erase(std::unique(dest.begin(),dest.end()),dest.end());
}

double EDepSim::PersistencyManager::FindTrajectoryAccuracy(
    G4VTrajectory* g4Traj, int point1, int point2) {
    if ((point2-point1) < 2) return 0;

    G4ThreeVector p1 = g4Traj->GetPoint(point1)->GetPosition();
    G4ThreeVector p2 = g4Traj->GetPoint(point2)->GetPosition();

    if ( (p2-p1).mag() < fTrajectoryPointAccuracy) return 0;

    G4ThreeVector dir = (p2-p1).unit();

    int step = (point2-point1)/10 + 1;

    double approach = 0.0;
    for (int p = point1+1; p<point2; p = p + step) {
        p2 = g4Traj->GetPoint(p)->GetPosition() - p1;
        approach = std::max((p2 - (dir*p2)*dir).mag(), approach);
    }

    return approach;
}

int EDepSim::PersistencyManager::SplitTrajectory(G4VTrajectory* g4Traj,
                                                 int point1, int point2) {

    int point3 = 0.5*(point1 + point2);
    if (point3 <= point1) EDepSimThrow("Points too close to split");
    if (point2 <= point3) EDepSimThrow("Points too close to split");
    double bestAccuracy = FindTrajectoryAccuracy(g4Traj, point1, point3);

    bestAccuracy = std::max(FindTrajectoryAccuracy(g4Traj, point3, point2),
                            bestAccuracy);
    for (int p = point1+1; p<point2-1; ++p) {
        double a1 = FindTrajectoryAccuracy(g4Traj,point1, p);
        double a2 = FindTrajectoryAccuracy(g4Traj,p, point2);
        double accuracy = std::max(a1,a2);
        if (accuracy < bestAccuracy) {
            point3 = p;
            bestAccuracy  = accuracy;
        }
    }

    return point3;
}

void
EDepSim::PersistencyManager::SelectTrajectoryPoints(std::vector<int>& selected,
                                                    G4VTrajectory* g4Traj) {

    selected.clear();

    // Only save points for EDepSim::Trajectory
    EDepSim::Trajectory* ndTraj = dynamic_cast<EDepSim::Trajectory*>(g4Traj);
    if (ndTraj == nullptr) {
        EDepSimError("Trajectory not from EDepSim"
                     << " " << g4Traj->GetTrackID()
                     << " " << g4Traj->GetParentID()
                     << " " << g4Traj->GetParticleName());
        return;
    }

    if (ndTraj->GetPointEntries() < 1) {
        EDepSimError("Trajectory with no points"
                     << " " << ndTraj->GetTrackID()
                     << " " << ndTraj->GetParentID()
                     << " " << ndTraj->GetParticleName());
        return;
    }

    ////////////////////////////////////
    // Save the first point of the trajectory.
    ////////////////////////////////////
    selected.push_back(0);

    /////////////////////////////////////
    // Save the last point of the trajectory.
    /////////////////////////////////////
    int lastIndex = ndTraj->GetPointEntries()-1;
    if (lastIndex < 1) {
        EDepSimError("Trajectory with one point"
                     << " " << ndTraj->GetTrackID()
                     << " " << ndTraj->GetParentID()
                     << " " << ndTraj->GetParticleName());
        return;
    }
    selected.push_back(lastIndex);

    //////////////////////////////////////////////
    // Short out trajectories that don't create any energy deposit in a
    // sensitive detector.  These are trajectories that disappear from the
    // detector, so we don't need to record the extra trajectory points.  The
    // starting and stopping point of the particle are recorded in the
    // trajectory.
    //////////////////////////////////////////////
    if (ndTraj->GetSDTotalEnergyDeposit() < 1*eV) return; // ~1.2 um photon

    //////////////////////////////////////////////
    // Find the trajectory points where particles are entering and leaving the
    // detectors.
    //////////////////////////////////////////////
    EDepSim::TrajectoryPoint* edepPoint
        = dynamic_cast<EDepSim::TrajectoryPoint*>(ndTraj->GetPoint(0));
    G4String prevVolumeName = edepPoint->GetPhysVolName();
    for (int tp = 1; tp < lastIndex; ++tp) {
        edepPoint
            = dynamic_cast<EDepSim::TrajectoryPoint*>(ndTraj->GetPoint(tp));
        if (edepPoint == nullptr) {
            EDepSimError("ndTraj " << typeid(*ndTraj).name());
            EDepSimError("g4Point " << typeid(*ndTraj->GetPoint(tp)).name());
            EDepSimError("Trajectory with invalid point"
                         << " " << ndTraj->GetTrackID()
                         << " " << ndTraj->GetParentID()
                         << " " << ndTraj->GetParticleName());
            if (ndTraj->GetAttDefs()) {
                for (auto& p : *ndTraj->GetAttDefs()) {
                    EDepSimError("  Att Def " << p.first
                                 << ";" << p.second.GetName()
                                 << ";" << p.second.GetDesc()
                                 << ";" << p.second.GetExtra()
                                 << ";" << p.second.GetValueType());
                }
            }
            if (ndTraj->CreateAttValues()) {
                for (auto& v : *ndTraj->CreateAttValues()){
                    EDepSimError("  Att Val "
                                 << v.GetName()
                                 << ";" << v.GetValue()
                                 << ";" << v.GetShowLabel());
                }
            }

            throw;
        }
        G4String volumeName = edepPoint->GetPhysVolName();
        // Save the point on a boundary crossing for volumes where we are
        // saving the entry and exit points.
        if (SaveTrajectoryBoundary(ndTraj,edepPoint->GetStepStatus(),
                                   volumeName,prevVolumeName)) {
            selected.push_back(tp);
        }
        prevVolumeName = volumeName;
    }

    //////////////////////////////////////////////
    // Save trajectory points where there is an "interesting" step.
    //////////////////////////////////////////////
    for (int tp = 1; tp < lastIndex; ++tp) {
        edepPoint
            = dynamic_cast<EDepSim::TrajectoryPoint*>(ndTraj->GetPoint(tp));
        // Apply the trajectory point rules first to see if the user has asked
        // for this specific point.  A point might be selected multiple times,
        // but that's OK because duplicates will be rejected later.
        if (MatchesTrajectoryRule(edepPoint->GetProcessType(),
                                  edepPoint->GetProcessSubType(),
                                  edepPoint->GetProcessDeposit(),
                                  2)) {
            selected.push_back(tp);
        }
        // Don't save pure navigation....
        if (edepPoint->GetProcessType() == fTransportation) continue;
        // Don't save book keeping steps (i.e. not a physics step)...
        if (edepPoint->GetProcessType() == fGeneral) continue;
        if (edepPoint->GetProcessType() == fUserDefined) continue;
        // Don't save continuous ionization steps...
        if (edepPoint->GetProcessType() == fElectromagnetic
            && edepPoint->GetProcessSubType() == fIonisation) continue;
        // Don't save multiple scattering steps...
        if (edepPoint->GetProcessType() == fElectromagnetic
            && edepPoint->GetProcessSubType() == fMultipleScattering) continue;
        // Don't save optical photon steps...
        if (edepPoint->GetProcessType() == fOptical) continue;
        // Don't save things below the threshold...
        if (edepPoint->GetProcessDeposit() < GetTrajectoryPointDeposit())
            continue;
        selected.push_back(tp);
    }

    //////////////////////////////////////////////
    // Make sure there aren't any duplicates in the selected trajectory points.
    //////////////////////////////////////////////
    std::sort(selected.begin(), selected.end());
    selected.erase(std::unique(selected.begin(), selected.end()),
                   selected.end());

    if (ndTraj->GetSDEnergyDeposit() < 1*eV) return;

    double desiredAccuracy = GetTrajectoryPointAccuracy();
    // Make sure that the trajectory accuracy stays in tolerance.
    for (int throttle = 0; throttle < 1000; ++throttle) {
        bool addPoint = false;
        for (std::vector<int>::iterator p1 = selected.begin();
             p1 != selected.end();
             ++p1) {
            std::vector<int>::iterator p2 = p1+1;
            if (p2==selected.end()) break;
            double trajectoryAccuracy = FindTrajectoryAccuracy(ndTraj,*p1,*p2);
            if (trajectoryAccuracy <= desiredAccuracy) continue;
            int split = SplitTrajectory(ndTraj,*p1,*p2);
            if (split < 0) continue;
            selected.push_back(split);
            addPoint = true;
            break;
        }
        std::sort(selected.begin(), selected.end());
        selected.erase(std::unique(selected.begin(), selected.end()),
                       selected.end());
        if (!addPoint) break;
    }
}
