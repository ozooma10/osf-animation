// @vitest-environment happy-dom
import { act, cleanup, renderHook } from "@octanejs/testing-library";
import { afterEach, expect, it, vi } from "vitest";
import { useBrowserController } from "../src/app/controller";
afterEach(() => {cleanup(); delete window.osfui;});
it("requests cast validation while the initial document is preparing to show", async () => {
  const listeners = new Map<string, (value: any) => void>();
  const send = vi.fn(() => true);
  window.osfui = {
    postMessage() {}, send, request: async () => ({}),
    on: (name, callback) => {listeners.set(name, callback); return () => listeners.delete(name);},
    state: {get: () => undefined, on: () => () => {}},
  } as NonNullable<Window["osfui"]>;
  const {result} = renderHook(() => useBrowserController());
  const emit = async (name: string, payload: any) => act(() => listeners.get(name)?.(payload));
  await emit("osf.animation.catalog.data", [{id:"neutral",roles:[{name:"subject"}],stages:[{clips:["neutral.af"]}]}]);
  await emit("osf.animation.library.data", []);
  expect(result.current.state.ready).toBe(true);
  expect(result.current.state.catalogReceived).toBe(true);
  expect(send).toHaveBeenCalledWith("osf.animation.castMatch", {tokens:[-1]});
});
