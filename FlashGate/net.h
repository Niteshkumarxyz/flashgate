#pragma once
void netServe(uint32_t bytes, uint32_t count, uint32_t channel);   // gives out the image that lies in partition app1
void netOta(uint32_t bytes, uint32_t rounds);      // fetches it and stores it in app1 while the jobs run

bool skip(FgMode m);                                // true when a mode is not part of this build
