// Typed facade over window.coronaNative.
//
// The engine registers every method on window.coronaNative (see
// CoronaEngine/docs/cef-dynamic-bridge.md). Calls are synchronous and throw on failure;
// this module only adds types and keeps the raw names in one place.

export interface SceneInfo {
  id: number
  name: string
  enabled: boolean
  simulation: boolean
}

export interface Vec3 {
  x?: number
  y?: number
  z?: number
}

/** The bridge takes arrays for vectors: [x, y, z]. */
export type Vec3Json = [number, number, number]

export interface EulerRadians {
  pitch?: number
  yaw?: number
  roll?: number
}

export interface Transform {
  position?: Vec3Json
  rotation?: EulerRadians
  scale?: Vec3Json
}

export interface AssetSummary {
  ready: number
  loading: number
  failed: number
}

export type AssetState = 'queued' | 'loading' | 'ready' | 'failed'

export interface ActorSummary {
  id: number
  guid: string
  name: string
  visible: boolean
  asset: AssetState
  transform: Transform
}

export interface ActorInfo extends ActorSummary {
  bounds?: { min: Vec3Json; max: Vec3Json }
  materials?: Record<string, unknown>[]
}

export interface ActorDesc {
  name?: string
  guid?: string
  transform?: Transform
  visible?: boolean
  geometry?: { model?: string; model_id?: number; import_flags?: number; scale?: number }
  mechanics?: {
    body?: 'static' | 'dynamic' | 'phantom'
    mass?: number
    restitution?: number
    damping?: number
    lock_linear?: [boolean, boolean, boolean]
    lock_angular?: [boolean, boolean, boolean]
  }
  materials?: Record<string, unknown>[]
}

type RawBridge = Record<string, (...args: unknown[]) => unknown>

const raw: RawBridge | undefined = (window as unknown as { coronaNative?: RawBridge })
  .coronaNative

export const bridgeAvailable = raw !== undefined

function call<T>(method: string, ...args: unknown[]): T {
  const fn = raw?.[method]
  if (!fn) {
    throw new Error(`coronaNative is missing "${method}" (host did not install the bridge)`)
  }
  return fn(...args) as T
}

export const corona = {
  // engine
  info: () => call<{ version: string; initialized: boolean; should_exit: boolean }>('engine.info'),

  // scenes
  listScenes: () => call<SceneInfo[]>('scene.list'),
  createScene: (name: string) => call<number>('scene.create', name),
  destroyScene: (scene: number) => call<void>('scene.destroy', scene),
  sceneInfo: (scene: number) =>
    call<SceneInfo & { assets: AssetSummary; actors: number; cameras: number }>(
      'scene.info',
      scene,
    ),
  setSceneEnabled: (scene: number, enabled: boolean) =>
    call<void>('scene.set_enabled', scene, enabled),

  // actors
  listActors: (scene: number) => call<ActorSummary[]>('actor.list', scene),
  createActor: (scene: number, desc: ActorDesc) => call<number>('actor.create', scene, desc),
  destroyActor: (scene: number, actor: number) => call<void>('actor.destroy', scene, actor),
  actorInfo: (scene: number, actor: number) => call<ActorInfo>('actor.info', scene, actor),
  setTransform: (scene: number, actor: number, transform: Transform) =>
    call<void>('actor.set_transform', scene, actor, transform),
  setVisible: (scene: number, actor: number, visible: boolean) =>
    call<void>('actor.set_visible', scene, actor, visible),
  setActorName: (scene: number, actor: number, name: string) =>
    call<void>('actor.set_name', scene, actor, name),

  // models
  importModel: (scene: number, path: string) => call<number>('model.import', scene, path),
  modelState: (scene: number, model: number) => call<AssetState>('model.state', scene, model),
  releaseModel: (scene: number, model: number) => call<void>('model.release', scene, model),
}

/** Polls until the model leaves queued/loading. The engine ticks in the host loop. */
export async function waitForModel(
  scene: number,
  model: number,
  timeoutMs = 30_000,
): Promise<AssetState> {
  const deadline = Date.now() + timeoutMs
  for (;;) {
    const state = corona.modelState(scene, model)
    if (state === 'ready' || state === 'failed') return state
    if (Date.now() > deadline) throw new Error(`model ${model} did not settle in time`)
    await new Promise((resolve) => setTimeout(resolve, 16))
  }
}
