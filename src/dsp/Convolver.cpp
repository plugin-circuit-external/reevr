// ==================================================================================
// Copyright (c) 2012 HiFi-LoFi
//
// This is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
// ==================================================================================

#include "Convolver.h"


class ConvolverBackgroundThread : public juce::Thread
{
public:
  explicit ConvolverBackgroundThread(Convolver& convolver) :
    juce::Thread("ConvolverBackgroundThread"),
    _convolver(convolver),
    started(startThread(Thread::Priority::high)) // Use a priority higher than the priority of normal threads
  {
  }
  
  
  virtual ~ConvolverBackgroundThread()
  {
    signalThreadShouldExit();
    notify();
    stopThread(1000);
  }
  
  
  virtual void run()
  {
    while (!threadShouldExit())
    {
      wait(-1);
      if (threadShouldExit())
      {
        return;
      }
      _convolver.doBackgroundProcessing();
      _convolver._backgroundProcessingFinished.store(1);
      _convolver._backgroundProcessingFinishedEvent.signal();
    }
  }
  
private:
  Convolver& _convolver;

public:
  const bool started;
};


// =================================================

Convolver::Convolver() :
  fftconvolver::TwoStageFFTConvolver(),
  _thread(),
  _backgroundProcessingFinished(1),
  _backgroundProcessingFinishedEvent(true)
{
  auto* thread = new ConvolverBackgroundThread(*this);
  _thread.reset(thread);
  _hasThread = thread->started;
  _backgroundProcessingFinishedEvent.signal();
}


Convolver::~Convolver()
{
  _thread = nullptr;
}

bool Convolver::isFinished()
{
    return (bool)_backgroundProcessingFinished.load();
}

bool Convolver::runPendingProcessing()
{
  if (!_pending)
    return false;
  _pending = false;
  doBackgroundProcessing();
  return true;
}

void Convolver::startBackgroundProcessing()
{
  if (!_hasThread)
  {
    _pending = true;
    return;
  }
  _backgroundProcessingFinished.store(0);
  _backgroundProcessingFinishedEvent.reset();
  _thread->notify();
}


void Convolver::waitForBackgroundProcessing()
{
  if (!_hasThread)
  {
    runPendingProcessing();
    return;
  }
  _backgroundProcessingFinishedEvent.wait();
}
