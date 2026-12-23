#pragma once

// Included in gpu_collision.cpp's implementation namespace. All final tests
// are triangle/triangle; node AABBs only prune candidates for those tests.
inline M::Vec3 rotate_motion_vertex(const M::Vec3& vertex, const M::Vec3& pivot,
                                    const M::Vec3& axis, const Float& angle) {
    const auto v=M::sub(vertex,pivot);
    return M::add(pivot,M::add(M::add(M::mul(v,cos(angle)),M::mul(M::cross(axis,v),sin(angle))),
        M::mul(axis,M::dot(axis,v)*(1.f-cos(angle)))));
}

inline Float triangle_separation(const std::array<M::Vec3,3>& a, const std::array<M::Vec3,3>& b) {
    std::array<M::Vec3,3> ea,eb;
    for(int i=0;i<3;++i) { ea[i]=M::sub(a[(i+1)%3],a[i]); eb[i]=M::sub(b[(i+1)%3],b[i]); }
    const auto na=M::cross(ea[0],ea[1]), nb=M::cross(eb[0],eb[1]);
    Float separation;
    separation=-huge;
    auto axis_test=[&](const M::Vec3& raw) {
        Float len; len=M::length(raw);
        $if (len>1e-8f) {
            const auto axis=M::mul(raw,1.f/len);
            Float amin,amax,bmin,bmax;
            amin=M::dot(a[0],axis); amax=amin; bmin=M::dot(b[0],axis); bmax=bmin;
            for(int i=1;i<3;++i) { amin=min(amin,M::dot(a[i],axis)); amax=max(amax,M::dot(a[i],axis));
                bmin=min(bmin,M::dot(b[i],axis)); bmax=max(bmax,M::dot(b[i],axis)); }
            separation=max(separation,max(bmin-amax,amin-bmax));
        }
    };
    axis_test(na); axis_test(nb);
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) axis_test(M::cross(ea[i],eb[j]));
    for(int i=0;i<3;++i) { axis_test(M::cross(na,ea[i])); axis_test(M::cross(nb,eb[i])); }
    return separation;
}

inline Float triangle_rotation_toi(const std::array<M::Vec3,3>& a, const std::array<M::Vec3,3>& b,
                                  const M::Vec3& pivot, const M::Vec3& axis, const Float& angle) {
    Float radius,amin,amax,bmin,bmax;
    radius=0.f; amin=M::dot(a[0],axis); amax=amin; bmin=M::dot(b[0],axis); bmax=bmin;
    for(int i=0;i<3;++i) {
        radius=max(radius,M::length(M::cross(axis,M::sub(a[i],pivot))));
        amin=min(amin,M::dot(a[i],axis)); amax=max(amax,M::dot(a[i],axis));
        bmin=min(bmin,M::dot(b[i],axis)); bmax=max(bmax,M::dot(b[i],axis));
    }
    Float time,speed;
    time=2.f; speed=radius*abs(angle);
    const auto na=M::cross(M::sub(a[1],a[0]),M::sub(a[2],a[0]));
    const auto nb=M::cross(M::sub(b[1],b[0]),M::sub(b[2],b[0]));
    // Projection on the rotation axis cannot change. This also permits turning
    // on a resting horizontal triangle without treating that contact as a wall.
    $if ((speed>1e-8f) && (max(bmin-amax,amin-bmax)<-1e-6f) &&
        (M::dot(na,na)>1e-18f) && (M::dot(nb,nb)>1e-18f)) {
        Uint step; Bool active; Float t;
        step=0u; active=true; t=0.f;
        $while (active && (step<32u)) {
            std::array<M::Vec3,3> rotated;
            for(int i=0;i<3;++i) rotated[i]=rotate_motion_vertex(a[i],pivot,axis,angle*t);
            const auto gap=triangle_separation(rotated,b);
            Float advance; advance=max(0.f,(gap-.0005f)/speed)*.9f;
            // Conservative advancement: angular speed bounds every vertex's
            // approach to this exact separating plane. No angular sampling can
            // jump through a thin triangle. Exhaustion retains the safe prefix.
            $if (advance<1e-5f) { time=t; active=false; }
            $else {
                $if (t+advance>=1.f) { time=2.f; active=false; }
                $else { t=t+advance; time=t; }
            }
            step=step+1u;
        }
    }
    return time;
}

inline void triangle_translation_toi(const std::array<M::Vec3,3>& a,
                                     const std::array<M::Vec3,3>& b,
                                     const M::Vec3& delta, Float& time, M::Vec3& normal) {
    std::array<M::Vec3,3> ea, eb;
    for(int i=0;i<3;++i) { ea[i]=M::sub(a[(i+1)%3],a[i]); eb[i]=M::sub(b[(i+1)%3],b[i]); }
    const auto na=M::cross(ea[0],ea[1]), nb=M::cross(eb[0],eb[1]);
    Float enter, leave, shallow;
    enter=-huge; leave=huge; shallow=huge;
    M::Vec3 entry_normal, overlap_normal;
    entry_normal.x=0.f; entry_normal.y=0.f; entry_normal.z=0.f;
    overlap_normal=entry_normal;
    Bool valid, initial;
    valid=(M::dot(na,na)>1e-18f) && (M::dot(nb,nb)>1e-18f);
    initial=true;
    auto axis_test=[&](const M::Vec3& raw) {
        Float len;
        len=M::length(raw);
        $if (len>1e-8f) {
            const auto axis=M::mul(raw,1.f/len);
            Float amin,amax,bmin,bmax,speed;
            amin=M::dot(a[0],axis); amax=amin; bmin=M::dot(b[0],axis); bmax=bmin;
            for(int i=1;i<3;++i) { amin=min(amin,M::dot(a[i],axis)); amax=max(amax,M::dot(a[i],axis));
                bmin=min(bmin,M::dot(b[i],axis)); bmax=max(bmax,M::dot(b[i],axis)); }
            // A millimetre contact tolerance on each separating axis, not a
            // replacement collision shape. Both windings and open meshes work.
            Float left,right;
            left=bmin-amax-.001f; right=bmax-amin+.001f;
            $if ((left>0.f) || (right<0.f)) { initial=false; }
            Float overlap;
            overlap=min(-left,right);
            $if (overlap<shallow) {
                shallow=overlap;
                overlap_normal=axis;
                $if (-left<right) { overlap_normal=M::mul(axis,-1.f); }
            }
            speed=M::dot(delta,axis);
            $if (abs(speed)<1e-9f) {
                $if ((left>0.f) || (right<0.f)) { valid=false; }
            } $else {
                Float t0,t1;
                t0=min(left/speed,right/speed); t1=max(left/speed,right/speed);
                $if (t0>enter) {
                    enter=t0; entry_normal=axis;
                    $if (speed>0.f) { entry_normal=M::mul(axis,-1.f); }
                }
                leave=min(leave,t1);
            }
        }
    };
    axis_test(na); axis_test(nb);
    for(int i=0;i<3;++i) for(int j=0;j<3;++j) axis_test(M::cross(ea[i],eb[j]));
    // Coplanar triangles need in-plane edge axes as well.
    for(int i=0;i<3;++i) { axis_test(M::cross(na,ea[i])); axis_test(M::cross(nb,eb[i])); }
    time=2.f; normal=entry_normal;
    $if (valid && (enter<=leave) && (leave>=0.f) && (enter<=1.f)) {
        $if (initial) {
            // An existing resting contact must not block tangential travel or
            // movement away from the surface.
            normal=overlap_normal;
            // Within the contact tolerance, a triangle edge can have a smaller
            // overlap than the supporting face. Using that edge axis snags feet
            // on internal tessellation seams. Prefer the actual obstacle face
            // when the moving triangle rests entirely on one side of its plane.
            const auto face=M::mul(nb,1.f/max(1e-9f,M::length(nb)));
            Float low,high;
            low=M::dot(M::sub(a[0],b[0]),face); high=low;
            for(int i=1;i<3;++i) {
                const auto distance=M::dot(M::sub(a[i],b[0]),face);
                low=min(low,distance); high=max(high,distance);
            }
            Float side,nearest;
            side=1.f; nearest=low;
            $if (low+high<0.f) { side=-1.f; nearest=-high; }
            $if ((nearest>=-.0012f) && (nearest<=.0012f)) {
                normal=M::mul(face,side);
                shallow=.001f-nearest;
            }
            $if (shallow>.0012f) { time=-min(.1f,shallow-.001f); }
            $else { $if (M::dot(delta,normal)<-1e-8f) { time=0.f; } }
        } $else { time=max(0.f,enter); }
    }
    // A resting mesh can enter a neighbouring floor triangle laterally without
    // initially overlapping it. Its in-plane edge axes must not turn the contact
    // tolerance into tiny vertical walls along every tessellation seam.
    const auto face=M::mul(nb,1.f/max(1e-9f,M::length(nb)));
    Float face_low,face_high,face_speed;
    face_low=M::dot(M::sub(a[0],b[0]),face); face_high=face_low;
    for(int i=1;i<3;++i) {
        const auto distance=M::dot(M::sub(a[i],b[0]),face);
        face_low=min(face_low,distance); face_high=max(face_high,distance);
    }
    face_speed=M::dot(delta,face);
    $if (((face_low>=-.0012f) && (face_speed>=-1e-8f)) ||
        ((face_high<=.0012f) && (face_speed<=1e-8f))) { time=2.f; }
}

struct MeshSweepKernel {
    MechanicsKernel<Floats, Floats, Floats,
                    Floats, Floats,
                    UInts, UInts, UInts, UInts,
                    std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t> pipeline;

    explicit MeshSweepKernel(bool rotation_only = false) {
        pipeline.compile(rotation_only ? "mechanics-mesh-turn" : "mechanics-mesh-sweep", [rotation_only](
            BufferVar<float> va, BufferVar<float> vb, BufferVar<float> bounds,
            BufferVar<float> state, BufferVar<float> output,
            BufferVar<std::uint32_t> ia, BufferVar<std::uint32_t> ib, BufferVar<std::uint32_t> nodes, BufferVar<std::uint32_t> leaves,
            Uint count, Uint first, Uint node_count, Uint obstacle) {
            Uint lane,ta;
            lane=dispatch_id(); ta=first+lane;
            $if (lane<count) {
                const auto offset=load3(state,0u), delta=load3(state,3u);
                const auto pivot=load3(state,20u), axis=load3(state,6u);
                std::array<M::Vec3,3> a;
                for(std::uint32_t c=0;c<3;++c) {
                    a[c]=load3(va,ia.read(ta*3u+c, false)*3u);
                    if(!rotation_only) a[c]=M::add(rotate_motion_vertex(a[c],pivot,axis,state.read(23u, false)),offset);
                }
                std::array<Float,3> lo,hi;
                lo[0]=min(min(a[0].x,a[1].x),a[2].x)+min(0.f,delta.x)-.002f;
                lo[1]=min(min(a[0].y,a[1].y),a[2].y)+min(0.f,delta.y)-.002f;
                lo[2]=min(min(a[0].z,a[1].z),a[2].z)+min(0.f,delta.z)-.002f;
                hi[0]=max(max(a[0].x,a[1].x),a[2].x)+max(0.f,delta.x)+.002f;
                hi[1]=max(max(a[0].y,a[1].y),a[2].y)+max(0.f,delta.y)+.002f;
                hi[2]=max(max(a[0].z,a[1].z),a[2].z)+max(0.f,delta.z)+.002f;
                if(rotation_only) {
                    Float reach; reach=0.f;
                    for(int c=0;c<3;++c) reach=max(reach,M::length(M::cross(axis,M::sub(a[c],pivot)))*abs(state.read(19u, false)));
                    for(int c=0;c<3;++c) { lo[c]=lo[c]-reach; hi[c]=hi[c]+reach; }
                }
                Float best,best_b;
                best=2.f; best_b=-1.f;
                M::Vec3 normal;
                normal.x=0.f; normal.y=0.f; normal.z=0.f;
                Uint node;
                node=0u;
                Bool active;
                if(rotation_only) active=abs(state.read(19u, false))>1e-8f;
                else active=M::dot(delta,delta)>1e-14f;
                $while ((node<node_count) && active) {
                    Bool overlap;
                    overlap=true;
                    for(std::uint32_t axis=0;axis<3;++axis)
                        $if ((lo[axis]>bounds.read(node*bounds_size+axis+3u, false)) ||
                            (hi[axis]<bounds.read(node*bounds_size+axis, false))) { overlap=false; }
                    Uint meta;
                    meta=node*node_size;
                    $if (overlap) {
                        $if (nodes.read(meta+4u, false)==1u) {
                            Uint k,end;
                            k=nodes.read(meta, false); end=k+nodes.read(meta+1u, false);
                            $while (k<end) {
                                Uint tb;
                                tb=leaves.read(k, false);
                                std::array<M::Vec3,3> b;
                                for(std::uint32_t c=0;c<3;++c) b[c]=load3(vb,ib.read(tb*3u+c, false)*3u);
                                Float t;
                                M::Vec3 n;
                                Bool candidate;
                                candidate=(min(min(b[0].x,b[1].x),b[2].x)<=hi[0]) &&
                                    (max(max(b[0].x,b[1].x),b[2].x)>=lo[0]) &&
                                    (min(min(b[0].y,b[1].y),b[2].y)<=hi[1]) &&
                                    (max(max(b[0].y,b[1].y),b[2].y)>=lo[1]) &&
                                    (min(min(b[0].z,b[1].z),b[2].z)<=hi[2]) &&
                                    (max(max(b[0].z,b[1].z),b[2].z)>=lo[2]);
                                $if (candidate) {
                                    if(rotation_only) {
                                        t=triangle_rotation_toi(a,b,pivot,axis,state.read(19u, false));
                                        n.x=0.f; n.y=0.f; n.z=0.f;
                                    } else triangle_translation_toi(a,b,delta,t,n);
                                    $if (t<best) { best=t; normal=n; best_b=ocarina::cast<float>(tb); }
                                }
                                k=k+1u;
                            }
                            node=nodes.read(meta+2u, false);
                        } $else { node=nodes.read(meta+3u, false); }
                    } $else { node=nodes.read(meta+2u, false); }
                }
                Uint o;
                o=lane*record_size;
                output.write(o, best, false);
                output.write(o+1u, normal.x, false); output.write(o+2u, normal.y, false); output.write(o+3u, normal.z, false);
                output.write(o+4u, ocarina::cast<float>(obstacle), false); output.write(o+5u, ocarina::cast<float>(ta), false); output.write(o+6u, best_b, false);
                for(std::uint32_t i=7;i<record_size;++i) output.write(o+i, 0.f, false);
            }
        });
    }
};

struct MeshSlideKernel {
    MechanicsKernel<Floats, Floats,
                    std::uint32_t, std::uint32_t> pipeline;

    MeshSlideKernel() {
        pipeline.compile("mechanics-mesh-slide", [](
            BufferVar<float> state, BufferVar<float> contact,
            Uint iteration, Uint snap) {
            $if (dispatch_id()==0u) {
                $if (snap==2u) {
                    state.write(23u, state.read(19u, false)*max(0.f,min(1.f,contact.read(0u, false))), false);
                    $if (contact.read(0u, false)<1.f) {
                        state.write(11u, 1.f, false);
                        state.write(15u, contact.read(4u, false), false); state.write(16u, contact.read(5u, false), false); state.write(17u, contact.read(6u, false), false);
                    }
                } $else {
                auto delta=load3(state,3u);
                Float fraction;
                fraction=max(0.f,min(1.f,contact.read(0u, false)));
                $if ((snap==0u) || ((fraction<1.f) && (contact.read(2u, false)>=.65f))) {
                    const auto moved=M::add(load3(state,0u),M::mul(delta,fraction));
                    state.write(0u, moved.x, false); state.write(1u, moved.y, false); state.write(2u, moved.z, false);
                }
                $if (contact.read(0u, false)<0.f) {
                    const auto correction=M::mul(load3(contact,1u),.0002f-contact.read(0u, false));
                    state.write(0u, state.read(0u, false)+correction.x, false);
                    state.write(1u, state.read(1u, false)+correction.y, false);
                    state.write(2u, state.read(2u, false)+correction.z, false);
                }
                delta=M::mul(delta,1.f-fraction);
                $if (contact.read(0u, false)<=1.f) {
                    auto normal=load3(contact,1u);
                    state.write(11u, 1.f, false);
                    for(std::uint32_t i=0;i<3;++i) state.write(12u+i, contact.read(1u+i, false), false);
                    state.write(15u, contact.read(4u, false), false); state.write(16u, contact.read(5u, false), false); state.write(17u, contact.read(6u, false), false);
                    $if (normal.y>=.65f) { state.write(9u, 1.f, false); }
                    $if (normal.y<-.1f) { state.write(10u, 1.f, false); }
                    Uint base;
                    base=24u+iteration*3u;
                    state.write(base, normal.x, false); state.write(base+1u, normal.y, false); state.write(base+2u, normal.z, false);
                    Float old_y;
                    old_y=delta.y;
                    for(std::uint32_t pass=0;pass<6;++pass) for(std::uint32_t p=0;p<6;++p) {
                        $if (p<=iteration) {
                            const auto n=load3(state,24u+p*3u);
                            delta=M::sub(delta,M::mul(n,min(0.f,M::dot(delta,n))));
                        }
                    }
                    $if ((normal.y>0.f) && (normal.y<.65f) && (delta.y>max(0.f,old_y))) {
                        delta.y=max(0.f,old_y);
                        M::Vec3 horizontal;
                        horizontal.x=normal.x; horizontal.y=0.f; horizontal.z=normal.z;
                        delta=M::sub(delta,M::mul(horizontal,min(0.f,M::dot(delta,horizontal))/max(1e-8f,M::dot(horizontal,horizontal))));
                    }
                    for(std::uint32_t p=0;p<6;++p) {
                        $if ((p<=iteration) && (M::dot(delta,load3(state,24u+p*3u))<-1e-5f)) {
                            delta.x=0.f; delta.y=0.f; delta.z=0.f;
                        }
                    }
                }
                state.write(3u, delta.x, false); state.write(4u, delta.y, false); state.write(5u, delta.z, false);
                // The seventh pass probes real triangle support after sliding.
                $if (iteration==5u) {
                    state.write(3u, 0.f, false); state.write(4u, state.read(18u, false), false); state.write(5u, 0.f, false);
                    state.write(9u, 0.f, false);
                }
                }
            }
        });
    }
};
